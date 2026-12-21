#include "FingerprintManager.hpp"
#include "LockoutManager.hpp"
#include "GPIOAllocator.hpp"
#include "app_event_loop.hpp"
#include "app_events.hpp"
#include "eventStructs.hpp"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <cstring>
#include <initializer_list>
#include <optional>
#include <vector>

static const char* TAG = "Fingerprint";

static constexpr const char* kNvsNs = "fpcfg";
static constexpr uart_port_t kUart = UART_NUM_1;
static constexpr int kBaud = 57600;            // R503 factory default
static constexpr int kPollMs = 150;            // finger polling period
static constexpr int kRetryHandshakeMs = 5000; // sensor not answering
static constexpr int kMaxFailures = 5;         // unknown fingers in a row ...
static constexpr int kCooldownMs = 30000;      // ... then ignore the sensor for this long

static int64_t nowMs() { return esp_timer_get_time() / 1000; }

namespace {
struct Settings {
  bool enabled = false;
  uint8_t rx = 255;
  uint8_t tx = 255;
};

Settings loadSettings() {
  Settings s;
  nvs_handle_t h;
  if (nvs_open(kNvsNs, NVS_READONLY, &h) == ESP_OK) {
    uint8_t v = 0;
    if (nvs_get_u8(h, "enabled", &v) == ESP_OK) s.enabled = v != 0;
    nvs_get_u8(h, "rx", &s.rx);
    nvs_get_u8(h, "tx", &s.tx);
    nvs_close(h);
  }
  return s;
}

bool storeSettings(const Settings& s) {
  nvs_handle_t h;
  if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) return false;
  bool ok = nvs_set_u8(h, "enabled", s.enabled ? 1 : 0) == ESP_OK && nvs_set_u8(h, "rx", s.rx) == ESP_OK &&
            nvs_set_u8(h, "tx", s.tx) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  return ok;
}

bool pinInList(uint8_t pin, const uint8_t* list, size_t n) {
  for (size_t i = 0; i < n; ++i)
    if (list[i] == pin) return true;
  return false;
}
} // namespace

// ---------------------------------------------------------------------------
// R503 packet protocol (same family as R305/R307/AS608)
// ---------------------------------------------------------------------------
namespace r503 {
constexpr uint8_t kCmdPacket = 0x01;
constexpr uint8_t kAckPacket = 0x07;
constexpr uint8_t kGenImg = 0x01;
constexpr uint8_t kImg2Tz = 0x02;
constexpr uint8_t kSearch = 0x04;
constexpr uint8_t kVfyPwd = 0x13;
constexpr uint8_t kTemplateNum = 0x1D;
constexpr uint8_t kOk = 0x00;
constexpr uint8_t kNoFinger = 0x02;
constexpr uint8_t kNotFound = 0x09;
constexpr uint16_t kLibrarySize = 200; // R503 capacity

struct Reply {
  uint8_t code = 0xFF;
  uint8_t data[16] = {};
  size_t dataLen = 0;
};

bool send(const uint8_t* payload, size_t len) {
  uint8_t buf[32];
  if (len + 11 > sizeof(buf)) return false;
  size_t i = 0;
  buf[i++] = 0xEF; buf[i++] = 0x01;
  buf[i++] = 0xFF; buf[i++] = 0xFF; buf[i++] = 0xFF; buf[i++] = 0xFF; // default address
  buf[i++] = kCmdPacket;
  const uint16_t plen = static_cast<uint16_t>(len + 2); // + checksum
  buf[i++] = plen >> 8; buf[i++] = plen & 0xFF;
  uint16_t sum = kCmdPacket + (plen >> 8) + (plen & 0xFF);
  for (size_t k = 0; k < len; ++k) { buf[i++] = payload[k]; sum += payload[k]; }
  buf[i++] = sum >> 8; buf[i++] = sum & 0xFF;
  uart_flush_input(kUart);
  return uart_write_bytes(kUart, buf, i) == static_cast<int>(i);
}

bool readExact(uint8_t* dst, size_t n, int64_t deadline) {
  size_t got = 0;
  while (got < n) {
    const int64_t left = deadline - nowMs();
    if (left <= 0) return false;
    const int r = uart_read_bytes(kUart, dst + got, n - got, pdMS_TO_TICKS(left));
    if (r < 0) return false;
    got += static_cast<size_t>(r);
  }
  return true;
}

std::optional<Reply> receive(int timeoutMs) {
  const int64_t deadline = nowMs() + timeoutMs;
  // Find the 0xEF01 start code.
  uint8_t b = 0, prev = 0;
  while (true) {
    if (!readExact(&b, 1, deadline)) return std::nullopt;
    if (prev == 0xEF && b == 0x01) break;
    prev = b;
  }
  uint8_t head[7]; // address(4) pid(1) len(2)
  if (!readExact(head, sizeof(head), deadline)) return std::nullopt;
  const uint8_t pid = head[4];
  const uint16_t len = (head[5] << 8) | head[6];
  if (pid != kAckPacket || len < 3 || len > 2 + 1 + sizeof(Reply::data)) return std::nullopt;
  uint8_t body[2 + 1 + sizeof(Reply::data)];
  if (!readExact(body, len, deadline)) return std::nullopt;
  uint16_t sum = pid + head[5] + head[6];
  for (size_t k = 0; k < len - 2u; ++k) sum += body[k];
  if (((sum >> 8) & 0xFF) != body[len - 2] || (sum & 0xFF) != body[len - 1]) return std::nullopt;
  Reply r;
  r.code = body[0];
  r.dataLen = len - 3u;
  memcpy(r.data, body + 1, r.dataLen);
  return r;
}

std::optional<Reply> command(std::initializer_list<uint8_t> payload, int timeoutMs = 1000) {
  std::vector<uint8_t> p(payload);
  if (!send(p.data(), p.size())) return std::nullopt;
  return receive(timeoutMs);
}
} // namespace r503

// ---------------------------------------------------------------------------
struct FingerprintManager::Impl {
  SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
  Settings settings;
  Status status;
  int64_t lastScanTs = 0;
  TaskHandle_t task = nullptr;
  std::vector<GPIOAllocator::GPIOLease> leases;

  void lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  void unlock() { xSemaphoreGive(mutex); }

  void setFound(bool found) {
    lock();
    status.sensorFound = found;
    unlock();
  }

  bool handshake() {
    auto r = r503::command({r503::kVfyPwd, 0, 0, 0, 0}, 500);
    if (!r || r->code != r503::kOk) return false;
    if (auto t = r503::command({r503::kTemplateNum}, 500); t && t->code == r503::kOk && t->dataLen >= 2) {
      lock();
      status.templateCount = (t->data[0] << 8) | t->data[1];
      unlock();
    }
    return true;
  }

  void publish(bool matched, uint16_t id, uint16_t score) {
    if (matched && LockoutManager::instance().isBlocked(LockoutManager::Method::Fingerprint)) {
      LockoutManager::instance().reportBlocked(LockoutManager::Method::Fingerprint,
                                               "\"fingerId\":" + std::to_string(id));
      lock();
      status.lastResult = "blocked";
      status.lastId = id;
      status.lastScore = score;
      lastScanTs = nowMs();
      unlock();
      return;
    }
    lock();
    status.lastResult = matched ? "match" : "no_match";
    status.lastId = matched ? id : -1;
    status.lastScore = matched ? score : 0;
    lastScanTs = nowMs();
    unlock();
    EventFingerprint ev{.matched = matched, .id = id, .score = score};
    std::vector<uint8_t> d;
    alpaca::serialize(ev, d);
    AppEventLoop::publish(FINGERPRINT_EVENT, FINGERPRINT_SCAN, d.data(), d.size());
    ESP_LOGI(TAG, "Finger %s (id %u, score %u)", matched ? "recognized" : "not recognized", id, score);
  }

  // Waits until the finger is lifted, so one touch gives one result.
  void waitForRelease() {
    const int64_t until = nowMs() + 5000;
    while (nowMs() < until) {
      auto r = r503::command({r503::kGenImg}, 500);
      if (!r) return;
      if (r->code == r503::kNoFinger) return;
      vTaskDelay(pdMS_TO_TICKS(kPollMs));
    }
  }

  static void taskEntry(void* arg) { static_cast<Impl*>(arg)->run(); }

  void run() {
    int failures = 0;
    int64_t cooldownUntil = 0;
    bool found = false;
    while (true) {
      if (!found) {
        found = handshake();
        setFound(found);
        if (!found) {
          vTaskDelay(pdMS_TO_TICKS(kRetryHandshakeMs));
          continue;
        }
        ESP_LOGI(TAG, "Sensor found");
      }
      if (nowMs() < cooldownUntil) {
        vTaskDelay(pdMS_TO_TICKS(500));
        continue;
      }
      auto img = r503::command({r503::kGenImg}, 500);
      if (!img) {
        // No answer: sensor unplugged or link broken.
        ESP_LOGW(TAG, "Sensor stopped answering");
        found = false;
        setFound(false);
        continue;
      }
      if (img->code == r503::kNoFinger) {
        vTaskDelay(pdMS_TO_TICKS(kPollMs));
        continue;
      }
      if (img->code != r503::kOk) {
        vTaskDelay(pdMS_TO_TICKS(kPollMs));
        continue;
      }
      auto tz = r503::command({r503::kImg2Tz, 1});
      if (!tz || tz->code != r503::kOk) {
        waitForRelease();
        continue;
      }
      auto res = r503::command({r503::kSearch, 1, 0, 0, r503::kLibrarySize >> 8, r503::kLibrarySize & 0xFF}, 2000);
      if (res && res->code == r503::kOk && res->dataLen >= 4) {
        const uint16_t id = (res->data[0] << 8) | res->data[1];
        const uint16_t score = (res->data[2] << 8) | res->data[3];
        failures = 0;
        publish(true, id, score);
      } else if (res && res->code == r503::kNotFound) {
        publish(false, 0, 0);
        if (++failures >= kMaxFailures) {
          failures = 0;
          cooldownUntil = nowMs() + kCooldownMs;
          ESP_LOGW(TAG, "%d unknown fingers in a row: sensor ignored for %d s", kMaxFailures, kCooldownMs / 1000);
        }
      }
      waitForRelease();
    }
  }

  std::string start() {
    const uint8_t rx = settings.rx, tx = settings.tx;
    if (rx == 255 || tx == 255 || rx == tx) return "RX and TX pins must be set and different";
    auto claim = [&](uint8_t pin, GPIOAllocator::PinRole role, gpio_mode_t mode, const char* tag) -> bool {
      auto lease = GPIOAllocator::instance().acquire(gpio_num_t(pin), mode, role, GPIOAllocator::PinConsumer::Hardware, tag);
      if (!lease) return false;
      leases.push_back(std::move(lease.value()));
      return true;
    };
    if (!claim(rx, GPIOAllocator::PinRole::GpioIn, GPIO_MODE_INPUT, "FP_RX") ||
        !claim(tx, GPIOAllocator::PinRole::GpioOut, GPIO_MODE_OUTPUT, "FP_TX")) {
      leases.clear();
      return "A selected pin is already in use or not allowed";
    }
    uart_config_t cfg = {};
    cfg.baud_rate = kBaud;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;
    if (uart_driver_install(kUart, 256, 0, 0, nullptr, 0) != ESP_OK ||
        uart_param_config(kUart, &cfg) != ESP_OK ||
        uart_set_pin(kUart, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
      leases.clear();
      return "Could not start the serial port";
    }
    // Idle-high input so a missing sensor does not read noise.
    gpio_set_pull_mode(gpio_num_t(rx), GPIO_PULLUP_ONLY);
    if (xTaskCreate(taskEntry, "fingerprint", 3072, this, 3, &task) != pdPASS) {
      return "Could not start the task";
    }
    return {};
  }
};

FingerprintManager& FingerprintManager::instance() {
  static FingerprintManager inst;
  return inst;
}

void FingerprintManager::ensureImpl() {
  if (!m) m = new Impl();
}

void FingerprintManager::begin() {
  ensureImpl();
  m->settings = loadSettings();
  m->lock();
  m->status.enabled = m->settings.enabled;
  m->status.rxPin = m->settings.rx;
  m->status.txPin = m->settings.tx;
  m->unlock();
  if (!m->settings.enabled) {
    ESP_LOGI(TAG, "Fingerprint sensor disabled");
    return;
  }
  const std::string err = m->start();
  if (!err.empty()) {
    ESP_LOGE(TAG, "Not started: %s", err.c_str());
    m->lock();
    m->status.error = err;
    m->unlock();
  }
}

std::string FingerprintManager::saveSettings(bool enabled, uint8_t rxPin, uint8_t txPin) {
  ensureImpl();
  if (enabled) {
    if (rxPin == 255 || txPin == 255) return "Choose both pins";
    if (rxPin == txPin) return "RX and TX must be different pins";
    for (uint8_t pin : {rxPin, txPin}) {
      if (pin >= GPIO_NUM_MAX || !GPIO_IS_VALID_GPIO(pin)) return "Invalid pin " + std::to_string(pin);
      if (pinInList(pin, RESTRICTED_PINS, sizeof(RESTRICTED_PINS)) || pinInList(pin, STRAPPING_PINS, sizeof(STRAPPING_PINS))) {
        return "GPIO " + std::to_string(pin) + " cannot be used (reserved or strapping pin)";
      }
    }
  }
  Settings s{.enabled = enabled, .rx = rxPin, .tx = txPin};
  if (!storeSettings(s)) return "Could not save the settings";
  return {};
}

FingerprintManager::Status FingerprintManager::status() {
  ensureImpl();
  m->lock();
  Status s = m->status;
  const int64_t ts = m->lastScanTs;
  m->unlock();
  s.lastScanAgeS = ts > 0 ? static_cast<uint32_t>((nowMs() - ts) / 1000) : 0;
  const Settings stored = loadSettings();
  s.enabledAfterReboot = stored.enabled;
  if (!s.enabled) {
    s.rxPin = stored.rx;
    s.txPin = stored.tx;
  }
  return s;
}
