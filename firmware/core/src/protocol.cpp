#include "hg/protocol.hpp"

#include "hg/crypto.hpp"

namespace hg::proto {

bool parse_binary(const uint8_t* data, size_t len, BinaryFrame& out) {
  if (len < kBinaryHeader) return false;
  uint8_t ch = data[0];
  if (ch < static_cast<uint8_t>(Channel::Audio) || ch > static_cast<uint8_t>(Channel::Face)) return false;
  out.channel = static_cast<Channel>(ch);
  out.stream = data[1];
  out.seq = static_cast<uint16_t>(data[2] | (data[3] << 8));
  out.payload = data + kBinaryHeader;
  out.payload_len = len - kBinaryHeader;
  return true;
}

void write_binary_header(uint8_t* dst, Channel channel, uint8_t stream, uint16_t seq) {
  dst[0] = static_cast<uint8_t>(channel);
  dst[1] = stream;
  dst[2] = static_cast<uint8_t>(seq & 0xFF);
  dst[3] = static_cast<uint8_t>(seq >> 8);
}

std::string device_id_for_key(const uint8_t* key, size_t len) {
  crypto::Digest d = crypto::sha256(key, len);
  return std::string(kDeviceIdPrefix) + crypto::hex(d.data(), 8);
}

std::string auth_mac(const uint8_t* key, size_t key_len, std::string_view device_id, std::string_view nonce) {
  std::string msg = kAuthContext;
  msg.append(device_id.data(), device_id.size());
  msg.push_back('|');
  msg.append(nonce.data(), nonce.size());
  crypto::Digest mac =
      crypto::hmac_sha256(key, key_len, reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
  return crypto::base64_encode(mac.data(), mac.size());
}

std::string ota_mac(const uint8_t* key, size_t key_len, std::string_view device_id, std::string_view nonce,
                    std::string_view sha256_hex, size_t size) {
  std::string msg = kOtaContext;
  msg.append(device_id.data(), device_id.size());
  msg.push_back('|');
  msg.append(nonce.data(), nonce.size());
  msg.push_back('|');
  msg.append(sha256_hex.data(), sha256_hex.size());
  msg.push_back('|');
  msg += std::to_string(size);
  crypto::Digest mac =
      crypto::hmac_sha256(key, key_len, reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
  return crypto::base64_encode(mac.data(), mac.size());
}

std::string wifi_mac(const uint8_t* key, size_t key_len, std::string_view device_id, std::string_view nonce,
                     std::string_view op, std::string_view to, std::string_view ssid) {
  std::string msg = kWifiContext;
  for (std::string_view part : {device_id, nonce, op, to}) {
    msg.append(part.data(), part.size());
    msg.push_back('|');
  }
  msg.append(ssid.data(), ssid.size());
  crypto::Digest mac =
      crypto::hmac_sha256(key, key_len, reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
  return crypto::base64_encode(mac.data(), mac.size());
}

json::Value message(std::string_view type) {
  json::Value v = json::Value::object();
  v.set("type", type);
  return v;
}

}  // namespace hg::proto
