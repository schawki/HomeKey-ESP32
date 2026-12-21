#include "NukiManager.hpp"
#include "MqttManager.hpp"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <cstring>
#include <fmt/format.h>

#if CONFIG_BT_NIMBLE_ENABLED
#include "NukiLock.h"
#include "NukiBleScanner.hpp"
#endif

static const char* TAG = "Nuki";

// Settings live in their own NVS namespace; the Nuki library keeps its pairing
// data in a Preferences namespace named after kDeviceName.
static constexpr const char* kNvsNs = "nukicfg";
static constexpr const char* kDeviceName = "HomeKeyReader"; // shown in the Nuki app, max 15 chars
static constexpr int kPairingWindowS = 60;
static constexpr int kActionRetries = 3;

static int64_t nowMs() { return esp_timer_get_time() / 1000; }

const char* NukiManager::actionName(Action a) {
  switch (a) {
    case Action::Unlock: return "unlock";
    case Action::Lock: return "lock";
    case Action::Unlatch: return "unlatch";
    case Action::LockNGo: return "lockngo";
    case Action::LockNGoUnlatch: return "lockngo_unlatch";
  }
  return "unknown";
}

bool NukiManager::actionFromName(const std::string& name, Action& out) {
  for (Action a : {Action::Unlock, Action::Lock, Action::Unlatch, Action::LockNGo, Action::LockNGoUnlatch}) {
    if (name == actionName(a)) { out = a; return true; }
  }
  return false;
}

NukiManager& NukiManager::instance() {
  static NukiManager inst;
  return inst;
}

// ---------------------------------------------------------------------------
// Settings (NVS)
// ---------------------------------------------------------------------------
namespace {
struct Settings {
  bool enabled = false;
  uint32_t pin = 0;       // 0 = not set
  uint32_t deviceId = 0;  // random id this reader uses towards the lock
};

Settings loadSettings() {
  Settings s;
  nvs_handle_t h;
  if (nvs_open(kNvsNs, NVS_READONLY, &h) == ESP_OK) {
    uint8_t en = 0;
    if (nvs_get_u8(h, "enabled", &en) == ESP_OK) s.enabled = en != 0;
    nvs_get_u32(h, "pin", &s.pin);
    nvs_get_u32(h, "devid", &s.deviceId);
    nvs_close(h);
  }
  return s;
}

bool storeSettings(const Settings& s) {
  nvs_handle_t h;
  if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) return false;
  bool ok = nvs_set_u8(h, "enabled", s.enabled ? 1 : 0) == ESP_OK &&
            nvs_set_u32(h, "pin", s.pin) == ESP_OK &&
            nvs_set_u32(h, "devid", s.deviceId) == ESP_OK &&
            nvs_commit(h) == ESP_OK;
  nvs_close(h);
  return ok;
}
} // namespace

// ---------------------------------------------------------------------------
// Implementation
// ---------------------------------------------------------------------------
struct NukiManager::Impl {
  enum class CmdType : uint8_t { Action, Pair, Unpair, SetPin };
  struct Cmd {
    CmdType type;
    Action action;
    uint32_t pin;
    char source[16];
    char suffix[20];
  };

  SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
  Settings settings;
  Status status;
  int64_t lastActionTs = 0;
  MqttManager* mqtt = nullptr;
  QueueHandle_t queue = nullptr;
  TaskHandle_t task = nullptr;

#if CONFIG_BT_NIMBLE_ENABLED
  NukiBleScanner* scanner = nullptr;
  NukiLock::NukiLock* lock = nullptr;
  int64_t pairingUntil = 0;
#endif

  void lockStatus() { xSemaphoreTake(mutex, portMAX_DELAY); }
  void unlockStatus() { xSemaphoreGive(mutex); }

  std::string topic(const char* leaf) {
    if (!mqtt) return {};
    return mqtt->clientId() + "/nuki/" + leaf;
  }

  void publishStatus() {
    if (!mqtt || !mqtt->isConnected()) return;
    lockStatus();
    const Status s = status;
    unlockStatus();
    const char* link = !s.enabled ? "disabled" : s.pairing ? "pairing" : s.paired ? "paired" : "not_paired";
    mqtt->publish(topic("status"),
                  fmt::format(R"({{"link":"{}","paired":{},"rssi":{},"ble_address":"{}"}})",
                              link, s.paired ? "true" : "false", s.rssi, s.bleAddress),
                  0, true);
  }

  void publishResult(const char* action, const char* result, const char* source, int errorCode,
                     const std::string& suffix) {
    if (!mqtt || !mqtt->isConnected()) return;
    std::string safeSuffix;
    for (char ch : suffix) {
      if (ch == '"' || ch == '\\') safeSuffix += '\\';
      if (static_cast<unsigned char>(ch) >= 0x20) safeSuffix += ch;
    }
    std::string payload;
    if (errorCode >= 0) {
      payload = fmt::format(R"({{"action":"{}","result":"{}","source":"{}","suffix":"{}","error_code":"0x{:02X}","error":"{}"}})",
                            action, result, source, safeSuffix, errorCode, lockErrorName(errorCode));
    } else {
      payload = fmt::format(R"({{"action":"{}","result":"{}","source":"{}","suffix":"{}"}})", action, result, source,
                            safeSuffix);
    }
    mqtt->publish(topic("result"), payload, 0, false);
  }

  // Readable names for the error codes a Nuki lock reports (Smart Lock API).
  static const char* lockErrorName(int code) {
    switch (code) {
      case 0x20: return "not authorized";
      case 0x21: return "bad security PIN";
      case 0x22: return "bad nonce";
      case 0x23: return "bad parameter";
      case 0x24: return "invalid authorization";
      case 0x25: return "authorization disabled";
      case 0x26: return "remote access not allowed";
      case 0x27: return "outside allowed time";
      case 0x28: return "too many PIN attempts";
      case 0x40: return "auto unlock too recent";
      case 0x41: return "position unknown";
      case 0x42: return "motor blocked";
      case 0x43: return "clutch failure";
      case 0x44: return "motor timeout";
      case 0x45: return "busy";
      case 0x46: return "canceled";
      case 0x47: return "not calibrated";
      case 0x48: return "motor position limit";
      case 0x49: return "motor low voltage";
      case 0x4A: return "motor power failure";
      case 0x4B: return "clutch power failure";
      case 0x4C: return "battery too low";
      case 0x4D: return "lock firmware update needed";
      case 0xFD: return "bad CRC";
      case 0xFE: return "bad length";
      case 0xFF: return "unknown error";
      default: return "error";
    }
  }

#if CONFIG_BT_NIMBLE_ENABLED
  static const char* cmdResultName(Nuki::CmdResult r) {
    switch (r) {
      case Nuki::CmdResult::Success: return "success";
      case Nuki::CmdResult::Failed: return "failed";
      case Nuki::CmdResult::TimeOut: return "timeout";
      case Nuki::CmdResult::Working: return "working";
      case Nuki::CmdResult::NotPaired: return "not_paired";
      case Nuki::CmdResult::Lock_Busy: return "busy";
      default: return "error";
    }
  }

  void refreshLinkStatus() {
    const bool paired = lock->isPairedWithLock();
    const int rssi = lock->getRssi();
    const int64_t beaconTs = lock->getLastReceivedBeaconTs();
    std::string addr;
    if (paired) addr = std::string(lock->getBleAddress().toString());
    lockStatus();
    status.paired = paired;
    status.rssi = rssi;
    status.bleAddress = addr;
    status.pairing = pairingUntil > 0;
    status.lastBeaconAgeS = beaconTs > 0 ? static_cast<uint32_t>((nowMs() - beaconTs) / 1000) : 0;
    unlockStatus();
  }

  void doAction(const Cmd& c) {
    const char* name = actionName(c.action);
    if (!lock->isPairedWithLock()) {
      ESP_LOGW(TAG, "Action %s ignored: not paired", name);
      recordResult(name, "not_paired", c.source, -1, c.suffix);
      return;
    }
    const auto lockAction = static_cast<NukiLock::LockAction>(static_cast<uint8_t>(c.action));
    const size_t suffixLen = strnlen(c.suffix, sizeof(c.suffix));
    Nuki::CmdResult r = Nuki::CmdResult::Error;
    int errorCode = -1;
    for (int attempt = 1; attempt <= kActionRetries; ++attempt) {
      r = lock->lockAction(lockAction, 0, 0, suffixLen ? c.suffix : nullptr,
                           static_cast<uint8_t>(suffixLen));
      errorCode = (r == Nuki::CmdResult::Failed || r == Nuki::CmdResult::Lock_Busy)
                      ? static_cast<int>(static_cast<uint8_t>(lock->getLastError()))
                      : -1;
      ESP_LOGI(TAG, "Action %s (from %s) attempt %d: %s", name, c.source, attempt, cmdResultName(r));
      // Retry only when the Bluetooth link failed (timeout / link error) or the
      // lock was busy. When the lock answered with a refusal, retrying would
      // only repeat the same refusal (and log it again on the lock).
      const bool retry = r == Nuki::CmdResult::TimeOut || r == Nuki::CmdResult::Error ||
                         r == Nuki::CmdResult::Lock_Busy;
      if (!retry) break;
      vTaskDelay(pdMS_TO_TICKS(r == Nuki::CmdResult::Lock_Busy ? 1000 : 200));
    }
    recordResult(name, cmdResultName(r), c.source, errorCode, c.suffix);
  }

  void recordResult(const char* action, const char* result, const char* source, int errorCode = -1,
                    const char* suffix = "") {
    lockStatus();
    status.lastAction = action;
    status.lastResult = result;
    status.lastSource = source;
    status.lastErrorCode = errorCode;
    status.lastError = errorCode >= 0 ? lockErrorName(errorCode) : "";
    lastActionTs = nowMs();
    unlockStatus();
    publishResult(action, result, source, errorCode, suffix ? std::string(suffix) : std::string());
  }

  void handle(const Cmd& c) {
    switch (c.type) {
      case CmdType::Action:
        doAction(c);
        break;
      case CmdType::Pair:
        if (lock->isPairedWithLock()) {
          ESP_LOGI(TAG, "Already paired");
          break;
        }
        pairingUntil = nowMs() + kPairingWindowS * 1000;
        ESP_LOGI(TAG, "Pairing started for %d s: hold the lock's button until its ring lights up", kPairingWindowS);
        break;
      case CmdType::Unpair:
        pairingUntil = 0;
        lock->unPairNuki();
        ESP_LOGI(TAG, "Pairing data removed from this reader");
        break;
      case CmdType::SetPin:
        lock->saveUltraPincode(c.pin);
        ESP_LOGI(TAG, "Security PIN updated");
        break;
    }
    refreshLinkStatus();
    publishStatus();
  }

  void runPairingStep() {
    if (pairingUntil == 0) return;
    if (nowMs() > pairingUntil) {
      pairingUntil = 0;
      ESP_LOGW(TAG, "Pairing timed out");
      refreshLinkStatus();
      publishStatus();
      return;
    }
    if (lock->pairNuki(Nuki::AuthorizationIdType::App) == Nuki::PairingResult::Success) {
      pairingUntil = 0;
      ESP_LOGI(TAG, "Paired with the lock");
      refreshLinkStatus();
      publishStatus();
    }
  }

  static void taskEntry(void* arg) { static_cast<Impl*>(arg)->run(); }

  void run() {
    scanner = new NukiBleScanner();
    scanner->begin(kDeviceName);
    lock = new NukiLock::NukiLock(kDeviceName, settings.deviceId);
    if (settings.pin != 0) lock->saveUltraPincode(settings.pin, false);
    lock->initialize();
    lock->registerBleScanner(scanner);
    lock->setConnectTimeout(3);
    lock->setDisconnectTimeout(2000);
    lock->setGeneralTimeout(10000);
    lock->setCommandTimeout(3000);
    refreshLinkStatus();
    ESP_LOGI(TAG, "Nuki link started (%s)", status.paired ? "paired" : "not paired");

    int64_t lastHousekeeping = 0;
    bool lastMqtt = false;
    Cmd c;
    while (true) {
      const TickType_t wait = pairingUntil ? pdMS_TO_TICKS(200) : pdMS_TO_TICKS(500);
      if (xQueueReceive(queue, &c, wait) == pdTRUE) {
        handle(c);
      }
      runPairingStep();
      lock->updateConnectionState();  // drops idle connections
      const int64_t t = nowMs();
      if (t - lastHousekeeping > 5000) {
        lastHousekeeping = t;
        scanner->keepAlive();
        refreshLinkStatus();
        const bool mqttUp = mqtt && mqtt->isConnected();
        if (mqttUp && !lastMqtt) publishStatus();  // (re)connected: retained status
        lastMqtt = mqttUp;
      }
    }
  }
#endif
};

void NukiManager::ensureImpl() {
  if (!m) m = new Impl();
}

void NukiManager::begin(MqttManager* mqtt) {
  ensureImpl();
  m->mqtt = mqtt;
  m->settings = loadSettings();
  if (m->settings.deviceId == 0) {
    do { m->settings.deviceId = esp_random(); } while (m->settings.deviceId == 0);
    storeSettings(m->settings);
  }
  m->lockStatus();
  m->status.enabled = m->settings.enabled;
  m->status.pinSet = m->settings.pin != 0;
#if CONFIG_BT_NIMBLE_ENABLED
  m->status.supported = true;
#endif
  m->unlockStatus();

#if CONFIG_BT_NIMBLE_ENABLED
  if (!m->settings.enabled) {
    ESP_LOGI(TAG, "Nuki link disabled");
    return;
  }
  m->queue = xQueueCreate(4, sizeof(Impl::Cmd));
  xTaskCreatePinnedToCore(Impl::taskEntry, "nuki", 8192, m, 4, &m->task, 0);
#else
  ESP_LOGI(TAG, "Nuki link not available in this build (no Bluetooth)");
#endif
}

static void copyStr(char* dst, size_t len, const std::string& src) {
  strncpy(dst, src.c_str(), len - 1);
  dst[len - 1] = '\0';
}

bool NukiManager::requestAction(Action action, const char* source, const std::string& suffix) {
  if (!m || !m->queue) return false;
  Impl::Cmd c{};
  c.type = Impl::CmdType::Action;
  c.action = action;
  copyStr(c.source, sizeof(c.source), source ? source : "");
  copyStr(c.suffix, sizeof(c.suffix), suffix);
  if (xQueueSend(m->queue, &c, 0) != pdTRUE) {
    ESP_LOGW(TAG, "Action queue full, %s dropped", actionName(action));
    return false;
  }
  return true;
}

bool NukiManager::startPairing() {
  if (!m || !m->queue) return false;
  Impl::Cmd c{};
  c.type = Impl::CmdType::Pair;
  return xQueueSend(m->queue, &c, pdMS_TO_TICKS(100)) == pdTRUE;
}

bool NukiManager::unpair() {
  if (!m || !m->queue) return false;
  Impl::Cmd c{};
  c.type = Impl::CmdType::Unpair;
  return xQueueSend(m->queue, &c, pdMS_TO_TICKS(100)) == pdTRUE;
}

bool NukiManager::saveSettings(bool enabled, int64_t pin) {
  ensureImpl();
  Settings s = loadSettings();
  if (s.deviceId == 0) s.deviceId = m->settings.deviceId;
  s.enabled = enabled;
  const bool pinChanged = pin >= 0 && static_cast<uint32_t>(pin) != s.pin;
  if (pin >= 0) s.pin = static_cast<uint32_t>(pin);
  if (!storeSettings(s)) return false;
  m->lockStatus();
  m->status.pinSet = s.pin != 0;
  m->unlockStatus();
  // "enabled" is reported as the running state; a change applies after reboot.
  if (pinChanged && m->queue) {
    Impl::Cmd c{};
    c.type = Impl::CmdType::SetPin;
    c.pin = s.pin;
    xQueueSend(m->queue, &c, pdMS_TO_TICKS(100));
  }
  m->settings.pin = s.pin;
  return true;
}

NukiManager::Status NukiManager::status() {
  ensureImpl();
  m->lockStatus();
  Status s = m->status;
  const int64_t ts = m->lastActionTs;
  m->unlockStatus();
  s.lastActionAgeS = ts > 0 ? static_cast<uint32_t>((nowMs() - ts) / 1000) : 0;
  Settings stored = loadSettings();
  s.enabledAfterReboot = stored.enabled;
  return s;
}
