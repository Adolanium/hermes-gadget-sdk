#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hgp {

class CameraCapture {
 public:
  // Lazily initializes the board's optional camera and returns a compact
  // RGB565 still suitable for the gateway's bounded WebSocket action result.
  // The P4 7B drives an OV5647 through esp_video; the CoreS3 drives its
  // GC0308 through esp32-camera.
  bool capture_rgb565(std::vector<uint8_t>& image, uint16_t& width, uint16_t& height, std::string& error);

 private:
  bool init_attempted_ = false;
  const char* device_path_ = nullptr;
};

}  // namespace hgp
