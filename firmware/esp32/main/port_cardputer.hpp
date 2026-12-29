#pragma once
#include "port.hpp"
#if CONFIG_HG_BOARD_CARDPUTER_ADV || CONFIG_HG_BOARD_CARDPUTER_V11
#include "cardputer_keys.hpp"
#if CONFIG_HG_BOARD_CARDPUTER_V11
#include "cardputer_v11.hpp"
#endif
#include "cardputer_compose.hpp"

namespace hgp {
class CardputerKeyboard {
 public:
  /** Initialize the selected keyboard; false leaves it disabled. */
  bool begin(i2c_master_bus_handle_t bus);
  /** Drain key events on the app task, routing drafts and controls to App.
   * Call only with the initialized display wrapper. FIFO faults reset modifiers;
   * setup, active turns and other non-editable screens discard an open draft.
   */
  void poll(hg::App& app, hg::CardputerCompose& display);
#if CONFIG_HG_BOARD_CARDPUTER_V11
  bool ready() const { return initialized_; }
 private:
  bool initialized_ = false;
  hg::MatrixV11 matrix_;
#else
  bool ready() const { return dev_ != nullptr; }
 private:
  bool read(uint8_t reg, uint8_t& value);
  bool write(uint8_t reg, uint8_t value);
  /** Discard the bounded hardware FIFO and reset software modifier state. */
  bool flush();
  void recover();
  i2c_master_dev_handle_t dev_ = nullptr;
#endif
  hg::CardputerKeys keys_;
  uint32_t last_poll_ = 0;
};
}  // namespace hgp
#endif
