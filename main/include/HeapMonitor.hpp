#pragma once
/**
 * @file HeapMonitor.hpp
 * @brief Diagnostics: when the lowest free heap was reached and what was
 *        going on at that moment (HomeKit connections, web UI clients, Wi-Fi
 *        drops). Runs from a 250 ms esp_timer callback, no extra task.
 */
#include <atomic>
#include <cstdint>

namespace HeapMonitor {
struct Snapshot {
  uint32_t minFreeHeap = 0;      // esp_get_minimum_free_heap_size()
  int64_t minAtMs = -1;          // uptime (ms) when it was reached, -1 = unknown
  int hapClientsAtMin = -1;      // HomeKit connections open at that moment
  int wsClientsAtMin = -1;       // web UI clients connected at that moment
  uint32_t wifiDropsAtMin = 0;   // Wi-Fi disconnections counted so far at that moment
  int hapClientsNow = 0;
  int hapClientsMax = 0;         // most HomeKit connections seen at once
  uint32_t wifiDrops = 0;        // Wi-Fi disconnections since boot
};

void begin();
Snapshot snapshot();
/// Called by the web server when its WebSocket client list changes.
void setWsClients(int count);
} // namespace HeapMonitor
