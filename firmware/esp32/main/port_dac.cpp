// An optional Board Manager device plays its configured startup chime.
#include "port_bmgr.hpp"

namespace hgp {
bool dac_beep() {
  return bmgr_device("dac_speaker") != nullptr;
}

}  // namespace hgp
