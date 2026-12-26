// Serial console: every line goes to hg::App::console() on the app task, so the
// same commands work here, in the simulator and from `hermes-gadget provision`.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include <cstdio>
#include <cstring>
#include <string>

#include "esp_console.h"
#include "esp_log.h"
#include "hg/console_args.hpp"
#include "linenoise/linenoise.h"
#include "sdkconfig.h"
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#endif

namespace hgp::console {
namespace {

const char* TAG = "hg.console";

int run(int argc, char** argv) {
  const bool is_diag = argc && std::strcmp(argv[0], "diag") == 0;
  // The log copy needs no app task: it answers even while that task is stuck.
  if (is_diag && argc == 2 && std::strcmp(argv[1], "log") == 0) {
    std::string out = diag::recent_log();
    if (!out.empty() && out.back() != '\n') out += '\n';
    std::printf("%s@log end\n", out.c_str());
    return 0;
  }
  // ESP-IDF has already split the line and removed its quotes. `wifi` takes several
  // values that may hold spaces, so its arguments are quoted again.
  const bool server = argc && std::strcmp(argv[0], "server") == 0;
  const bool quote = server || (argc && std::strcmp(argv[0], "wifi") == 0);
  // The line can hold a Cloudflare secret: don't offer it again on the up arrow.
  if (server || (argc > 1 && std::strcmp(argv[1], "cf_access") == 0)) linenoiseHistoryFree();
  std::string line;
  for (int i = 0; i < argc; ++i) {
    if (i) line.push_back(' ');
    line += quote && i ? hg::quote_arg(argv[i]) : std::string(argv[i]);
  }
  // The app task answers on its own time. The slot outlives this function
  // if that answer comes after the wait below gave up.
  ConsoleRequest* req = ConsoleRequest::create();
  const bool posted = events::post(EventType::Console, line.data(), line.size(), 0, req);
  if (!posted) req->release();  // nobody will answer: drop the app task's share too
  if (posted && req->wait(3000)) {
    std::printf("%s\n", req->reply().c_str());
  } else if (is_diag && argc == 1) {
    // A stuck app task or a full event queue is what a hang report most needs to
    // show: the port answers for itself.
    std::printf("%s\n", diag::report_without_app().c_str());
  } else {
    std::printf("@error device busy\n");
  }
  req->release();
  return 0;
}

}  // namespace

void begin() {
  static const char* const kCommands[] = {"help",      "status", "diag",   "get",         "set",       "say",       "camera",
                                          "talk",      "release", "cancel", "new-session", "reconnect", "forget-key",
                                          "factory-reset", "settings", "wifi-setup", "wifi", "phone", "perf", "log", "face", "choose", "server"};
  for (const char* name : kCommands) {
    esp_console_cmd_t cmd = {};
    cmd.command = name;
    cmd.help = "Hermes Gadget command (see: help)";
    cmd.func = &run;
    esp_console_cmd_register(&cmd);
  }
  esp_console_repl_t* repl = nullptr;
  esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
  repl_cfg.prompt = "gadget>";
  repl_cfg.max_cmdline_length = 256;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
  // The USB Serial/JTAG block keeps its interrupt enables and status through a software reset,
  // and the driver installed below adds its two (bytes received, send buffer empty) without
  // clearing the rest; its handler acknowledges only those two. An M5Stack StopWatch came up
  // with BUS_RESET enabled as well (int_ena 0x0204) after esptool had talked to it, and without
  // it after a power cycle (0x0004). Plugged into USB while it ran, it went silent within
  // seconds and then restarted every 3.8 s from the interrupt watchdog inside
  // usb_serial_jtag_driver_install, until a reset over USB. So only the driver's own
  // interrupts stay enabled, and whatever else is pending is acknowledged.
  constexpr uint32_t kDriverInterrupts = USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT | USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY;
  const uint32_t enabled = usb_serial_jtag_ll_get_intr_ena_status();
  if (enabled & ~kDriverInterrupts)
    ESP_LOGW(TAG, "usb serial/jtag had interrupts enabled that nothing handles (int_ena 0x%04x); disabling them",
             static_cast<unsigned>(enabled));
  usb_serial_jtag_ll_disable_intr_mask(~kDriverInterrupts);
  usb_serial_jtag_ll_clr_intsts_mask(~kDriverInterrupts);
  esp_console_dev_usb_serial_jtag_config_t dev = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&dev, &repl_cfg, &repl));
#elif CONFIG_ESP_CONSOLE_USB_CDC
  esp_console_dev_usb_cdc_config_t dev = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_console_new_repl_usb_cdc(&dev, &repl_cfg, &repl));
#else
  esp_console_dev_uart_config_t dev = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_console_new_repl_uart(&dev, &repl_cfg, &repl));
#endif
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
  // With no USB host, ESP-IDF's read fails at once, and its console task then asks again every
  // 10 ms. A task that runs every tick leaves the idle task less than the three ticks tickless
  // idle wants, so a board started on battery never took light sleep while dozing: an M5Stack
  // StopWatch logged 0 s of it in 45 minutes of doze, and its usual share from the first plug-in
  // on, when the read blocks and stays blocked after the cable is gone. So the console starts
  // once a host is there. The wait looks twice a second, which light sleep fits between.
  const BaseType_t waiting = xTaskCreate(
      [](void* arg) {
        do vTaskDelay(pdMS_TO_TICKS(500));
        while (!usb_serial_jtag_is_connected());
        if (esp_console_start_repl(static_cast<esp_console_repl_t*>(arg)) == ESP_OK)
          ESP_LOGI(TAG, "console ready (type: help)");
        vTaskDelete(nullptr);
      },
      "hg-console-wait", 3072, repl, 1, nullptr);
  if (waiting != pdPASS) {
    // No memory for the wait: start as before, and say so. Without a host the console then asks
    // every 10 ms, which is the lesser loss beside having no console.
    ESP_LOGW(TAG, "no task to wait for a USB host; the console starts now");
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
    ESP_LOGI(TAG, "console ready (type: help)");
  }
#else
  ESP_ERROR_CHECK(esp_console_start_repl(repl));
  ESP_LOGI(TAG, "console ready (type: help)");
#endif
}

}  // namespace hgp::console
