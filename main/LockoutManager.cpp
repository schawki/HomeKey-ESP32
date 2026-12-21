#include "LockoutManager.hpp"
#include "GPIOAllocator.hpp"
#include "MqttManager.hpp"
#include "app_event_loop.hpp"
#include "app_events.hpp"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include <atomic>
#include <optional>
#include <vector>

static const char* TAG = "Lockout";
static constexpr const char* kNvsNs = "lockout";
static constexpr int kTickMs = 100;
static constexpr int kDebounceTicks = 3; // tamper level must be stable for 300 ms

static int64_t nowMs() { return esp_timer_get_time() / 1000; }

namespace {
std::string jsonEscape(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (char c : in) {
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
    else out += c;
  }
  return out;
}
} // namespace

struct LockoutManager::Impl {
  SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
  Settings settings;
  uint8_t activeTamperPin = 255;               // pin in use since boot
  std::optional<GPIOAllocator::GPIOLease> tamperLease;
  std::string tamperError;

  std::atomic<bool> locked{false};
  std::string reason;
  int64_t lockedAtMs = -1;

  // tamper (debounced)
  std::atomic<bool> tamperOpen{false};
  int lastRaw = -1;
  int stableTicks = 0;
  std::atomic<int64_t> maintenanceUntilMs{0};

  // Home Assistant reachability
  MqttManager* mqtt = nullptr;
  bool mqttConfigured = false;
  std::atomic<bool> haStatusOnline{true}; // "offline" on homeassistant/status sets false
  std::atomic<int64_t> unreachableSinceMs{-1};
  std::atomic<uint8_t> suspension{0};     // HaLossPolicy currently applied

  // refused attempts
  uint32_t attempts = 0;
  std::string lastAttempt;
  int64_t lastAttemptMs = -1;

  std::string topicBase, topicState, topicSet, topicAttempt;
  esp_timer_handle_t timer = nullptr;
  AppEventLoop::SubscriptionHandle changedSub;
  AppEventLoop::SubscriptionHandle attemptSub;

  void lockMutex() { xSemaphoreTake(mutex, portMAX_DELAY); }
  void unlockMutex() { xSemaphoreGive(mutex); }

  void notifyChanged() { AppEventLoop::publish(LOCKOUT_EVENT, LOCKOUT_CHANGED, nullptr, 0); }

  // ---- persistence --------------------------------------------------------
  void loadAll() {
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READONLY, &h) != ESP_OK) return;
    uint8_t v = 0;
    if (nvs_get_u8(h, "locked", &v) == ESP_OK) locked = v != 0;
    size_t len = 0;
    if (nvs_get_str(h, "reason", nullptr, &len) == ESP_OK && len > 1) {
      std::string r(len, '\0');
      nvs_get_str(h, "reason", r.data(), &len);
      r.resize(len - 1);
      reason = r;
    }
    if (nvs_get_u8(h, "bHk", &v) == ESP_OK) settings.blockHomeKey = v;
    if (nvs_get_u8(h, "bFp", &v) == ESP_OK) settings.blockFingerprint = v;
    if (nvs_get_u8(h, "bTag", &v) == ESP_OK) settings.blockTag = v;
    if (nvs_get_u8(h, "haUnlock", &v) == ESP_OK) settings.allowHaUnlock = v;
    if (nvs_get_u8(h, "haLoss", &v) == ESP_OK && v <= 2) settings.haLossPolicy = static_cast<HaLossPolicy>(v);
    uint16_t w = 0;
    if (nvs_get_u16(h, "haLossMin", &w) == ESP_OK && w >= 1) settings.haLossTimeoutMin = w;
    if (nvs_get_u8(h, "tPin", &v) == ESP_OK) settings.tamperPin = v;
    if (nvs_get_u16(h, "maintMin", &w) == ESP_OK && w >= 1) settings.maintenanceMin = w;
    nvs_close(h);
  }

  void persistState() {
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) return;
    lockMutex();
    const bool l = locked.load();
    const std::string r = reason;
    unlockMutex();
    nvs_set_u8(h, "locked", l ? 1 : 0);
    nvs_set_str(h, "reason", r.c_str());
    nvs_commit(h);
    nvs_close(h);
  }

  bool persistSettings(const Settings& s) {
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u8(h, "bHk", s.blockHomeKey) == ESP_OK && nvs_set_u8(h, "bFp", s.blockFingerprint) == ESP_OK &&
              nvs_set_u8(h, "bTag", s.blockTag) == ESP_OK && nvs_set_u8(h, "haUnlock", s.allowHaUnlock) == ESP_OK &&
              nvs_set_u8(h, "haLoss", static_cast<uint8_t>(s.haLossPolicy)) == ESP_OK &&
              nvs_set_u16(h, "haLossMin", s.haLossTimeoutMin) == ESP_OK && nvs_set_u8(h, "tPin", s.tamperPin) == ESP_OK &&
              nvs_set_u16(h, "maintMin", s.maintenanceMin) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
  }

  // ---- tamper switch ------------------------------------------------------
  void setupTamper() {
    activeTamperPin = settings.tamperPin;
    if (activeTamperPin == 255) return;
    auto lease = GPIOAllocator::instance().acquire(gpio_num_t(activeTamperPin), GPIO_MODE_INPUT,
                                                   GPIOAllocator::PinRole::GpioIn,
                                                   GPIOAllocator::PinConsumer::Hardware, "TAMPER");
    if (!lease) {
      tamperError = "The tamper pin is already in use or not allowed";
      ESP_LOGE(TAG, "%s (GPIO %u)", tamperError.c_str(), activeTamperPin);
      activeTamperPin = 255;
      return;
    }
    tamperLease.emplace(std::move(lease.value()));
    gpio_set_direction(gpio_num_t(activeTamperPin), GPIO_MODE_INPUT);
    gpio_set_pull_mode(gpio_num_t(activeTamperPin), GPIO_PULLUP_ONLY);
    // Read once right away: an enclosure opened while powered off is caught at boot.
    const bool open = gpio_get_level(gpio_num_t(activeTamperPin)) != 0;
    tamperOpen = open;
    lastRaw = open ? 1 : 0;
    stableTicks = kDebounceTicks;
    if (open) lockFrom("tamper");
  }

  void lockFrom(const char* why) {
    bool changed = false;
    lockMutex();
    if (!locked.load()) {
      locked = true;
      reason = why;
      lockedAtMs = nowMs();
      changed = true;
    }
    unlockMutex();
    if (changed) {
      ESP_LOGW(TAG, "Reader locked out (%s)", why);
      notifyChanged();
    }
  }

  // ---- periodic watcher (esp_timer, no extra task) ------------------------
  static void tickEntry(void* arg) { static_cast<Impl*>(arg)->tick(); }

  void tick() {
    bool changed = false;
    const int64_t now = nowMs();

    // Maintenance window end.
    const int64_t until = maintenanceUntilMs.load();
    if (until > 0 && now >= until) {
      maintenanceUntilMs = 0;
      changed = true;
    }

    // Tamper switch: closed (pressed, pin pulled to GND) = OK, open or cut = tamper.
    if (activeTamperPin != 255) {
      const int raw = gpio_get_level(gpio_num_t(activeTamperPin)) != 0 ? 1 : 0;
      if (raw == lastRaw) {
        if (stableTicks < kDebounceTicks) ++stableTicks;
      } else {
        lastRaw = raw;
        stableTicks = 1;
      }
      if (stableTicks >= kDebounceTicks && (raw != 0) != tamperOpen.load()) {
        tamperOpen = raw != 0;
        changed = true;
      }
      if (tamperOpen.load() && maintenanceUntilMs.load() == 0) lockFrom("tamper");
    }

    // Home Assistant reachability (only meaningful when MQTT is configured).
    if (mqttConfigured) {
      const bool reachable = mqtt && mqtt->isConnected() && haStatusOnline.load();
      if (reachable) {
        unreachableSinceMs = -1;
      } else if (unreachableSinceMs.load() < 0) {
        unreachableSinceMs = now;
      }
    }
    uint8_t sus = 0;
    if (mqttConfigured && settings.haLossPolicy != HaLossPolicy::Nothing && unreachableSinceMs.load() >= 0 &&
        now - unreachableSinceMs.load() >= int64_t(settings.haLossTimeoutMin) * 60000) {
      sus = static_cast<uint8_t>(settings.haLossPolicy);
    }
    if (sus != suspension.load()) {
      suspension = sus;
      ESP_LOGW(TAG, "Home Assistant unreachable policy: %s", sus == 0 ? "lifted" : "applied");
      changed = true;
    }

    if (changed) notifyChanged();
  }

  // ---- MQTT ---------------------------------------------------------------
  std::string tamperState() const {
    if (!tamperError.empty()) return "error";
    if (activeTamperPin == 255) return "disabled";
    if (maintenanceUntilMs.load() > 0) return "maintenance";
    return tamperOpen.load() ? "open" : "closed";
  }

  static const char* suspensionName(uint8_t s) {
    return s == 2 ? "everything" : s == 1 ? "fingerprints" : "none";
  }

  void publishState() {
    if (!mqtt || !mqtt->isConnected()) return;
    lockMutex();
    const std::string r = reason;
    const uint32_t att = attempts;
    const Settings st = settings;
    unlockMutex();
    const std::string payload =
        std::string("{\"locked\":") + (locked.load() ? "true" : "false") + ",\"reason\":\"" + jsonEscape(r) +
        "\",\"tamper\":\"" + tamperState() + "\",\"suspension\":\"" + suspensionName(suspension.load()) +
        "\",\"ha_unlock_allowed\":" + (st.allowHaUnlock ? "true" : "false") + ",\"blocks\":{\"homekey\":" +
        (st.blockHomeKey ? "true" : "false") + ",\"fingerprint\":" + (st.blockFingerprint ? "true" : "false") +
        ",\"tag\":" + (st.blockTag ? "true" : "false") + "},\"blocked_attempts\":" + std::to_string(att) + "}";
    mqtt->publish(topicState, payload, 1, true);
  }

  void setupMqtt(MqttManager* m) {
    mqtt = m;
    mqttConfigured = m && m->configured();
    if (!mqttConfigured) return;
    topicBase = m->clientId() + "/lockout";
    topicState = topicBase + "/state";
    topicSet = topicBase + "/set";
    topicAttempt = topicBase + "/attempt";
    m->addSubscription(topicSet, [this](const std::string& data) {
      if (data == "LOCK") {
        LockoutManager::instance().lock("home_assistant");
      } else if (data == "UNLOCK") {
        if (!settings.allowHaUnlock) {
          ESP_LOGW(TAG, "Unlock request from Home Assistant refused (not allowed in settings)");
          notifyChanged(); // republish the state so HA shows it is still locked
          return;
        }
        std::string err;
        if (!LockoutManager::instance().unlock("home_assistant", &err)) {
          ESP_LOGW(TAG, "Unlock request from Home Assistant refused: %s", err.c_str());
          notifyChanged();
        }
      }
    });
    // Home Assistant's own birth/last-will topic.
    m->addSubscription("homeassistant/status", [this](const std::string& data) {
      haStatusOnline = data != "offline";
    });
    m->addConnectedHook([this]() { publishState(); });
  }
};

// ---------------------------------------------------------------------------
LockoutManager& LockoutManager::instance() {
  static LockoutManager inst;
  if (!inst.m) inst.m = new Impl();
  return inst;
}

const char* LockoutManager::methodName(Method m) {
  switch (m) {
    case Method::HomeKey: return "homekey";
    case Method::Fingerprint: return "fingerprint";
    case Method::Tag: return "tag";
  }
  return "unknown";
}

void LockoutManager::begin(MqttManager* mqtt) {
  m->loadAll();
  if (m->locked.load()) {
    ESP_LOGW(TAG, "Reader is locked out (%s) since before this boot", m->reason.c_str());
  }
  m->changedSub = AppEventLoop::subscribe(LOCKOUT_EVENT, LOCKOUT_CHANGED, [this](const uint8_t*, size_t) {
    m->persistState();
    m->publishState();
  });
  m->attemptSub = AppEventLoop::subscribe(LOCKOUT_EVENT, LOCKOUT_ATTEMPT, [this](const uint8_t* data, size_t size) {
    if (!m->mqtt || !m->mqtt->isConnected() || !data || size == 0) return;
    m->mqtt->publish(m->topicAttempt, std::string(reinterpret_cast<const char*>(data), size), 1, false);
    m->publishState();
  });
  m->setupMqtt(mqtt);
  m->setupTamper();

  esp_timer_create_args_t args = {};
  args.callback = &Impl::tickEntry;
  args.arg = m;
  args.name = "lockout";
  if (esp_timer_create(&args, &m->timer) == ESP_OK) esp_timer_start_periodic(m->timer, kTickMs * 1000);
}

bool LockoutManager::isBlocked(Method method) {
  if (!m) return false;
  if (m->locked.load()) {
    switch (method) {
      case Method::HomeKey: if (m->settings.blockHomeKey) return true; break;
      case Method::Fingerprint: if (m->settings.blockFingerprint) return true; break;
      case Method::Tag: if (m->settings.blockTag) return true; break;
    }
  }
  const uint8_t sus = m->suspension.load();
  if (sus == static_cast<uint8_t>(HaLossPolicy::Everything)) return true;
  if (sus == static_cast<uint8_t>(HaLossPolicy::Fingerprints) && method == Method::Fingerprint) return true;
  return false;
}

void LockoutManager::lock(const char* reason) { m->lockFrom(reason); }

bool LockoutManager::unlock(const char* source, std::string* error) {
  if (m->activeTamperPin != 255 && m->tamperOpen.load() && m->maintenanceUntilMs.load() == 0) {
    if (error) *error = "The enclosure is open: close it (or start maintenance mode) first";
    return false;
  }
  bool changed = false;
  m->lockMutex();
  if (m->locked.load()) {
    m->locked = false;
    m->reason.clear();
    m->lockedAtMs = -1;
    changed = true;
  }
  m->unlockMutex();
  if (changed) {
    ESP_LOGW(TAG, "Lockout cleared (%s)", source);
    m->notifyChanged();
  }
  return true;
}

void LockoutManager::startMaintenance() {
  m->maintenanceUntilMs = nowMs() + int64_t(m->settings.maintenanceMin) * 60000;
  m->notifyChanged();
}

void LockoutManager::stopMaintenance() {
  m->maintenanceUntilMs = 0;
  m->notifyChanged();
}

std::string LockoutManager::saveSettings(const Settings& s) {
  Settings v = s;
  if (v.haLossTimeoutMin < 1) v.haLossTimeoutMin = 1;
  if (v.haLossTimeoutMin > 1440) v.haLossTimeoutMin = 1440;
  if (v.maintenanceMin < 1) v.maintenanceMin = 1;
  if (v.maintenanceMin > 240) v.maintenanceMin = 240;
  if (v.tamperPin != 255) {
    if (v.tamperPin >= GPIO_NUM_MAX || !GPIO_IS_VALID_GPIO(v.tamperPin)) return "Invalid tamper pin";
    for (uint8_t p : RESTRICTED_PINS) if (p == v.tamperPin) return "This pin cannot be used";
    for (uint8_t p : STRAPPING_PINS) if (p == v.tamperPin) return "Strapping pins cannot be used for the tamper switch";
  }
  if (!m->persistSettings(v)) return "Could not save the settings";
  m->lockMutex();
  const bool unlockChanged = m->settings.allowHaUnlock != v.allowHaUnlock;
  const uint8_t pinBefore = m->settings.tamperPin;
  m->settings = v;
  m->unlockMutex();
  m->notifyChanged();
  // Home Assistant entities depend on these two settings.
  if ((unlockChanged || pinBefore != v.tamperPin) && m->mqtt && m->mqtt->isConnected()) {
    m->mqtt->publishHassDiscovery();
  }
  return {};
}

LockoutManager::Status LockoutManager::status() {
  Status s;
  const int64_t now = nowMs();
  m->lockMutex();
  s.settings = m->settings;
  s.reason = m->reason;
  s.lockedAgeS = m->lockedAtMs >= 0 ? (now - m->lockedAtMs) / 1000 : -1;
  s.blockedAttempts = m->attempts;
  s.lastAttempt = m->lastAttempt;
  s.lastAttemptAgeS = m->lastAttemptMs >= 0 ? (now - m->lastAttemptMs) / 1000 : -1;
  m->unlockMutex();
  s.locked = m->locked.load();
  s.tamper = m->tamperState();
  s.tamperError = m->tamperError;
  const int64_t until = m->maintenanceUntilMs.load();
  s.maintenanceLeftS = until > now ? static_cast<uint32_t>((until - now) / 1000) : 0;
  s.mqttConfigured = m->mqttConfigured;
  s.haReachable = m->mqttConfigured && m->unreachableSinceMs.load() < 0;
  s.haUnreachableS = m->unreachableSinceMs.load() >= 0 ? static_cast<uint32_t>((now - m->unreachableSinceMs.load()) / 1000) : 0;
  s.suspension = Impl::suspensionName(m->suspension.load());
  return s;
}

void LockoutManager::reportBlocked(Method method, const std::string& detailsJson) {
  std::string payload = std::string("{\"event_type\":\"blocked\",\"method\":\"") + methodName(method) + "\"";
  if (!detailsJson.empty()) payload += "," + detailsJson;
  payload += ",\"reason\":\"" + std::string(m->locked.load() ? jsonEscape(m->reason) : "home_assistant_unreachable") + "\"}";
  m->lockMutex();
  ++m->attempts;
  m->lastAttempt = payload;
  m->lastAttemptMs = nowMs();
  m->unlockMutex();
  ESP_LOGW(TAG, "Refused opening: %s", payload.c_str());
  AppEventLoop::publish(LOCKOUT_EVENT, LOCKOUT_ATTEMPT, payload.data(), payload.size());
}
