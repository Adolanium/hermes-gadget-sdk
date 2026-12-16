#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include <atomic>
#include <cstdlib>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/queue.h"
#if CONFIG_HG_BOARD_CARDPUTER_ADV
#include "hg/protocol.hpp"
#endif

namespace hgp::events {
namespace {

const char* TAG = "hg.events";
QueueHandle_t queue = nullptr;
#if CONFIG_HG_BOARD_CARDPUTER_ADV
SemaphoreHandle_t firmware_slots = nullptr;
/** Identify complete firmware-channel events without interpreting their payload. */
bool firmware_frame(EventType type, const void* data, size_t len) {
  return type == EventType::WsBinary && data && len >= hg::proto::kBinaryHeader &&
         *static_cast<const uint8_t*>(data) == static_cast<uint8_t>(hg::proto::Channel::Firmware);
}
#endif
constexpr unsigned kDepth = 96;
std::atomic<uint32_t> dropped{0};  // posts that found the queue full or no memory
std::atomic<uint32_t> peak{0};     // the most events waiting at once

}  // namespace

// 96 deep: TTS bursts land ~13 ms apart at 24 kHz; 48 overflowed while the
// main task was busy draining into the speaker ring, dropping WsBinary frames
// (audible gaps). Still cheap: an Event is a few words, and payloads live on the heap.
void init() {
  queue = xQueueCreate(kDepth, sizeof(Event));
#if CONFIG_HG_BOARD_CARDPUTER_ADV
  // No PSRAM: the sender's 64 KB OTA window can exhaust internal RAM while
  // flash writes stall the app task. Keep at most four 4 KB chunks in flight
  // here; waiting on the receive task lets TCP apply backpressure to Hermes.
  firmware_slots = xSemaphoreCreateCounting(4, 4);
#endif
}

uint8_t* copy(const void* data, size_t len) {
  // Payloads may be large (WebSocket frames): prefer PSRAM when present.
  auto* out = static_cast<uint8_t*>(heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!out) out = static_cast<uint8_t*>(malloc(len + 1));
  if (!out) {
    ESP_LOGW(TAG, "out of memory for a %u byte event", static_cast<unsigned>(len));
    dropped.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
  }
  std::memcpy(out, data, len);
  out[len] = 0;
  return out;
}

namespace {
// Takes ev.data: freed here when the queue stays full for `wait`.
bool enqueue(const Event& ev, TickType_t wait) {
  if (xQueueSend(queue, &ev, wait) != pdTRUE) {
    ESP_LOGW(TAG, "event queue full; dropping event %d", static_cast<int>(ev.type));
    free(ev.data);
    dropped.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  const uint32_t waiting = uxQueueMessagesWaiting(queue);
  uint32_t seen = peak.load(std::memory_order_relaxed);
  while (waiting > seen && !peak.compare_exchange_weak(seen, waiting, std::memory_order_relaxed)) {
  }
  return true;
}
}  // namespace

/** Copy a payload into the app queue; the caller retains its source storage.
 * Cardputer firmware frames wait for a bounded receive slot before allocation.
 * The source must remain valid throughout that wait. Failed admission returns
 * false and releases the slot; successful admission transfers the copy to release().
 */
bool post(EventType type, const void* data, size_t len, uint32_t generation, ConsoleRequest* console) {
  Event ev{type, generation, nullptr, len, console};
#if CONFIG_HG_BOARD_CARDPUTER_ADV
  const bool firmware = firmware_frame(type, data, len);
  if (firmware && (!firmware_slots || xSemaphoreTake(firmware_slots, pdMS_TO_TICKS(2000)) != pdTRUE)) {
    ESP_LOGW(TAG, "timed out waiting for an OTA receive slot");
    return false;
  }
#endif
  if (data && len) {
    ev.data = copy(data, len);
    if (!ev.data) {
#if CONFIG_HG_BOARD_CARDPUTER_ADV
      if (firmware) xSemaphoreGive(firmware_slots);
#endif
      return false;
    }
  }
  TickType_t wait = pdMS_TO_TICKS(20);
#if CONFIG_HG_BOARD_CARDPUTER_ADV
  if (firmware) wait = pdMS_TO_TICKS(2000);
#endif
  if (!enqueue(ev, wait)) {
#if CONFIG_HG_BOARD_CARDPUTER_ADV
    if (firmware) xSemaphoreGive(firmware_slots);
#endif
    return false;
  }
  return true;
}

bool pending() { return queue && uxQueueMessagesWaiting(queue) != 0; }

bool post_copied(const Event& ev) { return enqueue(ev, pdMS_TO_TICKS(20)); }

hg::json::Value stats() {
  hg::json::Value s = hg::json::Value::object();
  s.set("waiting", queue ? static_cast<unsigned>(uxQueueMessagesWaiting(queue)) : 0u)
      .set("peak", static_cast<unsigned>(peak.load(std::memory_order_relaxed)))
      .set("depth", kDepth)
      .set("dropped", static_cast<unsigned>(dropped.load(std::memory_order_relaxed)));
  return s;
}

bool receive(Event& out, TickType_t wait) { return xQueueReceive(queue, &out, wait) == pdTRUE; }

/** Free a dispatched or stale event's owned copy and return its OTA slot.
 * The Cardputer receive gate counts an event until this release, including
 * while the app processes it. Clearing data prevents a second payload release.
 */
void release(Event& ev) {
#if CONFIG_HG_BOARD_CARDPUTER_ADV
  const bool firmware = firmware_frame(ev.type, ev.data, ev.len);
#endif
  free(ev.data);
  ev.data = nullptr;
#if CONFIG_HG_BOARD_CARDPUTER_ADV
  if (firmware) xSemaphoreGive(firmware_slots);
#endif
}

}  // namespace hgp::events
