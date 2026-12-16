#include "port_bmgr.hpp"

#include "dev_button.h"
#include "iot_button.h"

namespace hgp {

bool BmgrButtons::begin() {
  // The ESP-Mosaico Function (AI) key is TALK. BOOT is a fallback.
  for (const char* name : {"ai_button", "boot_button"}) {
    if (!esp_board_manager_check_name(name)) continue;
    const auto* device = static_cast<const dev_button_handles_t*>(bmgr_device(name));
    if (device && device->num_buttons) talk_ = device->button_handles[0];
    break;
  }
  return has_talk();
}

void BmgrButtons::poll(hg::App& app) {
  if (!talk_) return;
  const bool down = iot_button_get_key_level(static_cast<button_handle_t>(talk_)) != 0;
  if (down == pressed_) {
    stable_ = 0;
  } else if (++stable_ >= 3) {  // same three polls as the GPIO button port
    pressed_ = down;
    stable_ = 0;
    app.on_button(hg::Button::Talk, down);
  }
}

}  // namespace hgp
