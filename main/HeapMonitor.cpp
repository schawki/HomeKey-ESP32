#include "HeapMonitor.hpp"
#include "lwip/sockets.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_wifi.h"

namespace HeapMonitor {
namespace {
std::atomic<uint32_t> s_min{UINT32_MAX};
std::atomic<int64_t> s_minAtMs{-1};
std::atomic<int> s_hapAtMin{-1};
std::atomic<int> s_wsAtMin{-1};
std::atomic<uint32_t> s_dropsAtMin{0};
std::atomic<int> s_hapMax{0};
std::atomic<int> s_ws{0};
std::atomic<uint32_t> s_drops{0};
esp_timer_handle_t s_timer = nullptr;

constexpr uint16_t kHapPort = 1201; // homeSpan.setPortNum() in HomeKitLock.cpp

// Open HomeKit connections = connected TCP sockets on the HomeKit port.
int countHapConnections() {
  int n = 0;
  for (int fd = LWIP_SOCKET_OFFSET; fd < LWIP_SOCKET_OFFSET + CONFIG_LWIP_MAX_SOCKETS; ++fd) {
    sockaddr_storage local{}, peer{};
    socklen_t len = sizeof(local);
    if (lwip_getsockname(fd, reinterpret_cast<sockaddr*>(&local), &len) != 0) continue;
    uint16_t port = 0;
    if (local.ss_family == AF_INET) port = ntohs(reinterpret_cast<sockaddr_in*>(&local)->sin_port);
#if LWIP_IPV6
    else if (local.ss_family == AF_INET6) port = ntohs(reinterpret_cast<sockaddr_in6*>(&local)->sin6_port);
#endif
    if (port != kHapPort) continue;
    len = sizeof(peer);
    if (lwip_getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &len) == 0) ++n; // listening socket has no peer
  }
  return n;
}

void onWifiDisconnected(void*, esp_event_base_t, int32_t, void*) { s_drops.fetch_add(1); }

void tick(void*) {
  const int hap = countHapConnections();
  if (hap > s_hapMax.load()) s_hapMax.store(hap);
  const uint32_t m = esp_get_minimum_free_heap_size();
  if (m < s_min.load()) {
    // The minimum moved since the last tick (at most 250 ms ago): record what
    // was going on.
    s_min.store(m);
    s_minAtMs.store(esp_timer_get_time() / 1000);
    s_hapAtMin.store(hap);
    s_wsAtMin.store(s_ws.load());
    s_dropsAtMin.store(s_drops.load());
  }
}
} // namespace

void begin() {
  if (s_timer) return;
  esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &onWifiDisconnected, nullptr);
  esp_timer_create_args_t args = {};
  args.callback = &tick;
  args.name = "heapmon";
  if (esp_timer_create(&args, &s_timer) == ESP_OK) esp_timer_start_periodic(s_timer, 250 * 1000);
}

void setWsClients(int count) { s_ws.store(count); }

Snapshot snapshot() {
  Snapshot s;
  s.minFreeHeap = esp_get_minimum_free_heap_size();
  // If the minimum moved after the last tick, the moment is not known yet.
  if (s.minFreeHeap == s_min.load()) {
    s.minAtMs = s_minAtMs.load();
    s.hapClientsAtMin = s_hapAtMin.load();
    s.wsClientsAtMin = s_wsAtMin.load();
    s.wifiDropsAtMin = s_dropsAtMin.load();
  }
  s.hapClientsNow = countHapConnections();
  s.hapClientsMax = s_hapMax.load();
  s.wifiDrops = s_drops.load();
  return s;
}
} // namespace HeapMonitor
