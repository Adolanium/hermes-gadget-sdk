// Opus speaker audio: libopus (78/esp-opus, Xiph's BSD-licensed codec built
// fixed-point for ESP-IDF) decoding one packet per binary audio frame.
#include "port.hpp"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "opus.h"

namespace hgp {

namespace {
constexpr const char* TAG = "hg.opus";
}

OpusSpeakerDecoder::~OpusSpeakerDecoder() {
  if (decoder_) heap_caps_free(decoder_);
}

bool OpusSpeakerDecoder::begin(uint32_t sample_rate) {
  // Opus decodes at 8, 12, 16, 24 or 48 kHz; the gadget asks for its speaker rate.
  if (sample_rate != 8000 && sample_rate != 12000 && sample_rate != 16000 && sample_rate != 24000 &&
      sample_rate != 48000)
    return false;
  if (decoder_ && sample_rate == rate_) return opus_decoder_ctl(decoder_, OPUS_RESET_STATE) == OPUS_OK;
  if (decoder_) heap_caps_free(decoder_);
  // The state (about 18 KB) lives in PSRAM where a board has it; internal RAM otherwise.
  const int size = opus_decoder_get_size(1);
  decoder_ = static_cast<OpusDecoder*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!decoder_) decoder_ = static_cast<OpusDecoder*>(heap_caps_malloc(size, MALLOC_CAP_8BIT));
  if (!decoder_ || opus_decoder_init(decoder_, static_cast<opus_int32>(sample_rate), 1) != OPUS_OK) {
    ESP_LOGE(TAG, "decoder for %u Hz unavailable", static_cast<unsigned>(sample_rate));
    if (decoder_) heap_caps_free(decoder_);
    decoder_ = nullptr;
    return false;
  }
  rate_ = sample_rate;
  return true;
}

int OpusSpeakerDecoder::decode(const uint8_t* packet, size_t len, int16_t* pcm, size_t max_samples) {
  if (!decoder_ || len == 0) return -1;
  const int n = opus_decode(decoder_, packet, static_cast<opus_int32>(len), pcm, static_cast<int>(max_samples), 0);
  if (n < 0) {
    ESP_LOGW(TAG, "packet of %u bytes: %s", static_cast<unsigned>(len), opus_strerror(n));
    return -1;
  }
  return n;
}

namespace {
// Low complexity keeps a 40 ms frame to a few milliseconds; speech at 24 kbps
// still decodes clearly.
constexpr int kMicComplexity = 2;
// One encode peaks near 28 KB of stack (measured on a host build with these
// settings); Xtensa's register windows need more, so leave room.
constexpr uint32_t kEncodeStack = 48 * 1024;
}  // namespace

OpusMicEncoder::~OpusMicEncoder() {
  if (task_) vTaskDeleteWithCaps(task_);
  if (start_) vSemaphoreDelete(start_);
  if (done_) vSemaphoreDelete(done_);
  heap_caps_free(encoder_);
}

void OpusMicEncoder::task(void* self) {
  auto* e = static_cast<OpusMicEncoder*>(self);
  for (;;) {
    xSemaphoreTake(e->start_, portMAX_DELAY);
    e->job_result_ = opus_encode(e->encoder_, e->job_pcm_, static_cast<int>(e->job_samples_), e->job_out_,
                                 static_cast<opus_int32>(e->job_max_out_));
    xSemaphoreGive(e->done_);
  }
}

bool OpusMicEncoder::start_worker() {
  if (task_) return true;
  if (!start_) start_ = xSemaphoreCreateBinary();
  if (!done_) done_ = xSemaphoreCreateBinary();
  if (!start_ || !done_) return false;
  // The stack lives in PSRAM where a board has it; internal RAM otherwise. A
  // board with room for neither sends the relay plain PCM instead.
  const UBaseType_t prio = uxTaskPriorityGet(nullptr);
  if (xTaskCreateWithCaps(&OpusMicEncoder::task, "hg-opus", kEncodeStack, this, prio, &task_,
                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS &&
      xTaskCreateWithCaps(&OpusMicEncoder::task, "hg-opus", kEncodeStack, this, prio, &task_, MALLOC_CAP_8BIT) !=
          pdPASS) {
    task_ = nullptr;
    ESP_LOGE(TAG, "no memory for the Opus encoder's %u-byte stack", static_cast<unsigned>(kEncodeStack));
    return false;
  }
  return true;
}

bool OpusMicEncoder::begin(uint32_t sample_rate) {
  if (sample_rate != 8000 && sample_rate != 12000 && sample_rate != 16000 && sample_rate != 24000 && sample_rate != 48000)
    return false;
  if (!start_worker()) return false;
  if (encoder_ && rate_ == sample_rate) return opus_encoder_ctl(encoder_, OPUS_RESET_STATE) == OPUS_OK;
  heap_caps_free(encoder_);
  encoder_ = nullptr;
  rate_ = 0;
  // The state lives in PSRAM where a board has it, like the decoder's.
  const int size = opus_encoder_get_size(1);
  encoder_ = static_cast<OpusEncoder*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!encoder_) encoder_ = static_cast<OpusEncoder*>(heap_caps_malloc(size, MALLOC_CAP_8BIT));
  if (!encoder_ || opus_encoder_init(encoder_, static_cast<opus_int32>(sample_rate), 1, OPUS_APPLICATION_VOIP) != OPUS_OK) {
    ESP_LOGE(TAG, "Opus mic encoder didn't start");
    heap_caps_free(encoder_);
    encoder_ = nullptr;
    return false;
  }
  opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(24000));
  opus_encoder_ctl(encoder_, OPUS_SET_VBR(1));
  opus_encoder_ctl(encoder_, OPUS_SET_COMPLEXITY(kMicComplexity));
  rate_ = sample_rate;
  return true;
}

int OpusMicEncoder::encode(const int16_t* pcm, size_t samples, uint8_t* out, size_t max_out) {
  if (!encoder_) return -1;
  const int64_t start = esp_timer_get_time();
  job_pcm_ = pcm;
  job_samples_ = samples;
  job_out_ = out;
  job_max_out_ = max_out;
  xSemaphoreGive(start_);
  xSemaphoreTake(done_, portMAX_DELAY);
  const int n = job_result_;
  const auto us = static_cast<uint32_t>(esp_timer_get_time() - start);
  if (us > max_us_) max_us_ = us;
  return n < 0 ? -1 : static_cast<int>(n);
}

}  // namespace hgp
