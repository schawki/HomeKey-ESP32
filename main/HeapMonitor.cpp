#include "HeapMonitor.hpp"
#include "lwip/sockets.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include <cstdio>
#include <cstring>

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
std::atomic<int> s_webAtMin{-1};

// Last web requests (diagnostics), newest at s_reqNext - 1.
constexpr int kReq = 4;
struct Req { char uri[36]; int64_t ms; };
Req s_req[kReq] = {};
int s_reqNext = 0;
char s_reqAtMin[160] = {};
portMUX_TYPE s_reqMux = portMUX_INITIALIZER_UNLOCKED;

constexpr uint16_t kHapPort = 1201; // homeSpan.setPortNum() in HomeKitLock.cpp

// Connected TCP sockets whose local port is one of the given ports.
int countConnections(uint16_t p1, uint16_t p2) {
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
    if (port != p1 && port != p2) continue;
    len = sizeof(peer);
    if (lwip_getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &len) == 0) ++n;
  }
  return n;
}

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
    s_webAtMin.store(countConnections(80, 443));
    // Which web requests came just before.
    Req copy[kReq];
    int next;
    portENTER_CRITICAL(&s_reqMux);
    memcpy(copy, s_req, sizeof(copy));
    next = s_reqNext;
    portEXIT_CRITICAL(&s_reqMux);
    const int64_t now = esp_timer_get_time() / 1000;
    char buf[sizeof(s_reqAtMin)] = {};
    size_t used = 0;
    for (int i = 1; i <= kReq; ++i) {
      const Req& r = copy[(next - i + kReq) % kReq];
      if (!r.uri[0]) continue;
      const int w = snprintf(buf + used, sizeof(buf) - used, "%s%s %.1fs ago", used ? ", " : "", r.uri,
                             (now - r.ms) / 1000.0);
      if (w < 0 || used + w >= sizeof(buf)) break;
      used += w;
    }
    portENTER_CRITICAL(&s_reqMux);
    memcpy(s_reqAtMin, buf, sizeof(buf));
    portEXIT_CRITICAL(&s_reqMux);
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

void noteHttpRequest(const char* uri) {
  if (!uri || strncmp(uri, "/ws", 3) == 0) return; // WebSocket frames are not page requests
  const int64_t now = esp_timer_get_time() / 1000;
  portENTER_CRITICAL(&s_reqMux);
  Req& r = s_req[s_reqNext];
  strncpy(r.uri, uri, sizeof(r.uri) - 1);
  r.uri[sizeof(r.uri) - 1] = 0;
  r.ms = now;
  s_reqNext = (s_reqNext + 1) % kReq;
  portEXIT_CRITICAL(&s_reqMux);
}

Snapshot snapshot() {
  Snapshot s;
  s.minFreeHeap = esp_get_minimum_free_heap_size();
  // If the minimum moved after the last tick, the moment is not known yet.
  if (s.minFreeHeap == s_min.load()) {
    s.minAtMs = s_minAtMs.load();
    s.hapClientsAtMin = s_hapAtMin.load();
    s.wsClientsAtMin = s_wsAtMin.load();
    s.wifiDropsAtMin = s_dropsAtMin.load();
    s.webConnsAtMin = s_webAtMin.load();
    portENTER_CRITICAL(&s_reqMux);
    memcpy(s.requestsAtMin, s_reqAtMin, sizeof(s.requestsAtMin));
    portEXIT_CRITICAL(&s_reqMux);
  }
  s.hapClientsNow = countHapConnections();
  s.hapClientsMax = s_hapMax.load();
  s.wifiDrops = s_drops.load();
  return s;
}
} // namespace HeapMonitor
