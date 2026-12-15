// Still-image capture for the GC0308 on the M5Stack CoreS3, plus the
// hg::Camera implementation the camera screen drives: one esp32-camera
// instance, frame size switched between VGA (captures) and QVGA (the live
// preview), drawing straight into the panel framebuffer (the core's camera
// screen calls draw_preview from its render step, per the #294 plan). The
// sensor is clocked by its own on-board 20 MHz crystal (the ESP32 never
// drives XCLK — see the CoreS3 camera table on docs.m5stack.com), shares the
// internal I2C bus for SCCB, and produces RGB565 over the DVP. The camera's
// power/reset line lives on the AW9523B and is driven by
// CoreS3Board::camera_power() from main.cpp before the first capture.
#include "port_camera.hpp"

#include <cstring>
#include <utility>
#include <vector>

#include "esp_camera.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "camera_rgb565.hpp"
#include "hg/hal.hpp"
#include "port_bmgr.hpp"

#if HG_HAS_CUSTOM_HG_CAMERA && HG_HAS_CUSTOM_M5_CORES3
namespace hgp {
namespace {  // this file's state; the HAL functions below are the interface

constexpr const char* TAG = "hg.camera";

bool s_ready = false;         // the pipeline is running (started on demand)
bool s_start_failed = false;  // a start attempt failed this boot: the item hides until restart
const dev_custom_hg_camera_config_t* s_config = nullptr;

}  // namespace

bool begin_camera() {
  if (s_ready) return true;
  const auto* cfg = bmgr_config<dev_custom_hg_camera_config_t>("hg_camera");
  if (!cfg || !cfg->kind || std::strcmp(cfg->kind, "cores3_gc0308") != 0 || !cfg->pixel_format ||
      std::strcmp(cfg->pixel_format, "RGB565") != 0 || cfg->xclk_hz <= 0 || cfg->fb_count <= 0 ||
      cfg->output_width <= 0 || cfg->output_height <= 0 || cfg->output_width > cfg->width ||
      cfg->output_height > cfg->height || cfg->sccb_sda_gpio >= 0 || cfg->sccb_scl_gpio >= 0 ||
      cfg->scl_speed_hz != CONFIG_SCCB_CLK_FREQ) {
    ESP_LOGE(TAG, "invalid GC0308 configuration");
    return false;
  }
  int mode = 0;
  for (; mode < FRAMESIZE_INVALID; ++mode) {
    if (resolution[mode].width == cfg->width && resolution[mode].height == cfg->height) break;
  }
  if (mode == FRAMESIZE_INVALID) {
    ESP_LOGE(TAG, "unsupported GC0308 dimensions %dx%d", cfg->width, cfg->height);
    return false;
  }
  // esp32-camera selects an installed SCCB bus by controller number. Check
  // that it is the same handle the board package assigns to the sensor.
  void* shared = nullptr;
  i2c_master_bus_handle_t sccb = nullptr;
  if (esp_board_manager_get_periph_handle(cfg->peripheral_name, &shared) != ESP_OK ||
      i2c_master_get_bus_handle(cfg->sccb_port, &sccb) != ESP_OK || sccb != shared) {
    ESP_LOGE(TAG, "the GC0308 requires the existing BMGR SCCB bus");
    return false;
  }

  camera_config_t config{};
  config.pin_pwdn = cfg->pwdn_gpio;
  config.pin_reset = cfg->reset_gpio;
  // The LCD_CAM divider needs the crystal frequency even with XCLK unconnected.
  config.pin_xclk = cfg->xclk_gpio;
  config.xclk_freq_hz = cfg->xclk_hz;
  config.pin_sccb_sda = cfg->sccb_sda_gpio;
  config.pin_sccb_scl = cfg->sccb_scl_gpio;
  config.sccb_i2c_port = cfg->sccb_port;
  config.pin_d7 = cfg->d7_gpio;
  config.pin_d6 = cfg->d6_gpio;
  config.pin_d5 = cfg->d5_gpio;
  config.pin_d4 = cfg->d4_gpio;
  config.pin_d3 = cfg->d3_gpio;
  config.pin_d2 = cfg->d2_gpio;
  config.pin_d1 = cfg->d1_gpio;
  config.pin_d0 = cfg->d0_gpio;
  config.pin_vsync = cfg->vsync_gpio;
  config.pin_href = cfg->href_gpio;
  config.pin_pclk = cfg->pclk_gpio;
  config.pixel_format = PIXFORMAT_RGB565;
  config.frame_size = static_cast<framesize_t>(mode);
  config.fb_count = cfg->fb_count;
  config.fb_location = cfg->fb_in_psram ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
  config.grab_mode = cfg->grab_latest ? CAMERA_GRAB_LATEST : CAMERA_GRAB_WHEN_EMPTY;
  config.jpeg_quality = cfg->jpeg_quality;

  const esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "camera init failed: %s", esp_err_to_name(err));
    return false;
  }
  const auto* sensor = esp_camera_sensor_get();
  if (!sensor || sensor->slv_addr != cfg->sccb_addr) {
    ESP_LOGE(TAG, "camera found at an unexpected SCCB address");
    esp_camera_deinit();
    return false;
  }
  s_config = cfg;
  ESP_LOGI(TAG, "GC0308 ready: %dx%d RGB565", cfg->width, cfg->height);
  return true;
}

bool CameraCapture::capture_rgb565(std::vector<uint8_t>& image, uint16_t& width, uint16_t& height, std::string& error) {
  if (!s_ready) {
    if (s_start_failed) {
      error = "camera initialization failed earlier; restart the gadget after checking the GC0308 camera";
    } else {
      error = "camera is not running";
    }
    return false;
  }

  camera_fb_t* fb = esp_camera_fb_get();
  if (fb == nullptr) {
    error = "camera did not produce a usable frame";
    return false;
  }
  const uint16_t output_width = s_config->output_width, output_height = s_config->output_height;
  if (output_width > 640 || output_height > 512 || output_width > fb->width || output_height > fb->height ||
      fb->len != fb->width * fb->height * 2u) {
    esp_camera_fb_return(fb);
    error = "captured image exceeds the action-result limit";
    return false;
  }
  bool copied = true;
  if (fb->width == output_width && fb->height == output_height) {
    image.assign(fb->buf, fb->buf + fb->len);
  } else {
    image.resize(static_cast<size_t>(output_width) * output_height * 2);
    copied = downsample_rgb565(fb->buf, fb->len, fb->width, fb->height, fb->width * 2,
                              image.data(), image.size(), output_width, output_height);
  }
  esp_camera_fb_return(fb);
  if (!copied) {
    error = "camera did not produce a usable frame";
    return false;
  }

  // The GC0308 transfers the high byte of each 16-bit pixel first, so the DVP
  // frame buffer is byte-swapped relative to the little-endian layout the
  // gateway documents for image_b64.
  if (!swap_rgb565_bytes(image.data(), image.size())) {
    error = "captured image had an odd pixel payload";
    return false;
  }
  width = output_width;
  height = output_height;
  return true;
}

// ---------------------------------------------------------------------------
// hg::Camera for the CoreS3 camera screen (#294): the one camera instance runs
// at VGA and stays there — the sensor's frame buffers are allocated at VGA, and
// esp32-camera drops any frame smaller than its fb allocation, so switching to
// QVGA for the live view on the same instance yields no frames (found on
// hardware: every preview frame warned `cam_hal: FB-SIZE: 153600 != 614400`
// and none was queued). draw_preview instead blits each VGA frame scaled
// straight into the panel's window, which the capture path already uses.
// ---------------------------------------------------------------------------

void blit_preview(const uint8_t* source, uint32_t source_width, uint32_t source_height,
                  hg::Display& display, uint16_t x, uint16_t y, uint16_t w, uint16_t h, bool mirror_x) {
  const hg::DisplayInfo info = display.info();
  uint16_t* framebuffer = display.framebuffer();
  if (framebuffer == nullptr || w == 0 || h == 0) return;
  if (x + w > info.width || y + h > info.height) return;
  // The preview is mirrored horizontally, like a phone's front camera: the lens
  // faces the user, and the view moving the way the hand moves is what aiming
  // takes. The captured photo and the `camera.capture` action keep the sensor's
  // handedness — only this blit flips. The sensor sends the high byte first,
  // which is the byte order a big-endian RGB565 panel (this CoreS3's) takes, so
  // the raw pairs go out as they are; a little-endian framebuffer gets each
  // pair swapped as it is copied. The core draws the captured photo through a
  // Canvas, which applies the same byte order from the little-endian layout
  // capture() returns.
  const bool be = info.swap_bytes;
  for (uint16_t row = 0; row < h; ++row) {
    const uint32_t source_y = (static_cast<uint64_t>(row) * source_height) / h;
    const uint8_t* src = source + source_y * source_width * 2;
    uint16_t* dst = framebuffer + static_cast<uint32_t>(y + row) * info.width + x;
    for (uint16_t col = 0; col < w; ++col) {
      const uint32_t sample_x = (static_cast<uint64_t>(col) * source_width) / w;
      const uint32_t source_x = mirror_x ? source_width - 1 - sample_x : sample_x;
      const uint16_t raw = static_cast<uint16_t>(src[source_x * 2 + 1] << 8 | src[source_x * 2]);
      dst[col] = be ? raw : static_cast<uint16_t>(raw >> 8 | raw << 8);
    }
  }
  display.flush(y, y + h);
}

class CoreS3CameraHal final : public hg::Camera {
 public:
  void set_display(hg::Display* display) { display_ = display; }

  bool available() const override {
    // The board has a camera, and its first start either succeeded or has not
    // been tried yet; a failed start hides the settings item for the boot.
    return !s_start_failed;
  }

  bool draw_preview(uint16_t x, uint16_t y, uint16_t w, uint16_t h) override {
    if (display_ == nullptr || !s_ready || w == 0 || h == 0) return false;
    // Single-threaded: never wait on the driver. esp_camera_fb_get blocks up to
    // 4 s on an empty queue, which stalls the whole app and drops touch input;
    // the sensor outpaces the preview's ~10 fps cap, so an empty queue this tick
    // just means the next one draws.
    if (!esp_camera_available_frames()) return false;
    camera_fb_t* fb = esp_camera_fb_get();
    if (fb == nullptr) return false;
    if (fb->len != static_cast<size_t>(fb->width) * fb->height * 2) {
      esp_camera_fb_return(fb);
      return false;
    }
    const uint16_t fw = fb->width, fh = fb->height;
    // The frame is painted before it goes back to the driver: no copy, and no
    // per-frame scratch buffer, at the preview's ~10 fps. The VGA frame scales
    // into whatever window the core gives.
    blit_preview(fb->buf, fw, fh, *display_, x, y, w, h, s_config->preview_mirror_x);
    esp_camera_fb_return(fb);
    return true;
  }

  bool capture(Still& out, std::string& error) override {
    CameraCapture capture;
    return capture.capture_rgb565(out.pixels, out.width, out.height, error);
  }

 private:
  hg::Display* display_ = nullptr;
};

CoreS3CameraHal g_cores3_camera_hal;

hg::Camera* camera_hal() { return &g_cores3_camera_hal; }

void camera_hal_set_display(hg::Display* display) { g_cores3_camera_hal.set_display(display); }

// The pipeline starts on demand — when the camera mode opens or a capture
// arrives — and the caller powers the camera's rails and reset pulse first.
// A failed start latches for the boot (available() goes false). The board's
// board class owns the AW9523/PMIC writes; this only runs esp_camera.
bool camera_hal_begin() {
  if (s_ready) return true;
  if (s_start_failed) return false;
  if (!begin_camera()) {
    s_start_failed = true;
    return false;
  }
  s_ready = true;
  return true;
}

bool camera_hal_running() { return s_ready; }

bool camera_hal_start_failed() { return s_start_failed; }

// The counterpart to a start, called after esp_camera_init has stopped: the
// caller then drops the camera's reset pulse low and the rails off. The
// next start runs the rails, the reset pulse and esp_camera_init again.
void camera_hal_stop() {
  if (!s_ready) return;
  const esp_err_t err = esp_camera_deinit();
  s_ready = false;
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "camera deinit failed: %s (the next start re-inits anyway)", esp_err_to_name(err));
  } else {
    ESP_LOGI(TAG, "camera pipeline stopped");
  }
}

}  // namespace hgp
#endif
