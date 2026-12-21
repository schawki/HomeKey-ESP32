#pragma once
/**
 * @file LockoutManager.hpp
 * @brief Reader lockout: refuses openings by the reader when its enclosure was
 *        opened (optional tamper switch), when Home Assistant asks for it, or
 *        (optionally) while Home Assistant cannot be reached.
 *
 * - A lockout is stored in NVS: cutting the power or rebooting does not clear it.
 * - Clearing it is done from the web UI. Home Assistant may clear it only when
 *   the administrator explicitly allows it ("HA can restrict, never grant").
 * - Losing Home Assistant never blocks anything unless the administrator
 *   chooses a policy for it.
 * - Everything is optional: without a tamper switch, without MQTT, without a
 *   fingerprint sensor, the related parts simply stay inactive.
 */
#include <cstdint>
#include <string>

class MqttManager;

class LockoutManager {
public:
  enum class Method : uint8_t { HomeKey = 0, Fingerprint = 1, Tag = 2 };
  /// What to suspend while Home Assistant cannot be reached.
  enum class HaLossPolicy : uint8_t { Nothing = 0, Fingerprints = 1, Everything = 2 };

  struct Settings {
    bool blockHomeKey = true;
    bool blockFingerprint = true;
    bool blockTag = true;
    bool allowHaUnlock = false;
    HaLossPolicy haLossPolicy = HaLossPolicy::Nothing;
    uint16_t haLossTimeoutMin = 10;
    uint8_t tamperPin = 255; // 255 = no tamper switch
    uint16_t maintenanceMin = 15;
  };

  struct Status {
    Settings settings;
    bool locked = false;
    std::string reason;        // "tamper", "home_assistant", "web", ...
    int64_t lockedAgeS = -1;   // -1 = locked before this boot (age unknown)
    std::string tamper;        // "disabled", "closed", "open", "maintenance", "error"
    std::string tamperError;
    uint32_t maintenanceLeftS = 0;
    bool mqttConfigured = false;
    bool haReachable = false;
    uint32_t haUnreachableS = 0;
    std::string suspension;    // "none", "fingerprints", "everything"
    uint32_t blockedAttempts = 0;
    std::string lastAttempt;   // JSON of the last refused attempt
    int64_t lastAttemptAgeS = -1;
  };

  static LockoutManager& instance();

  /// Loads settings and state, starts the tamper/HA watcher. mqtt may be null.
  void begin(MqttManager* mqtt);

  /// True when openings with this method must be refused right now.
  bool isBlocked(Method m);

  /// Locks out the reader (stored in NVS).
  void lock(const char* reason);
  /// Clears the lockout. Refused while the enclosure is open.
  bool unlock(const char* source, std::string* error);

  void startMaintenance();
  void stopMaintenance();

  /// Validates and stores the settings. Tamper pin changes need a reboot.
  std::string saveSettings(const Settings& s);
  Status status();

  /// Called by the reader parts when they refuse an opening (any task).
  /// detailsJson: a JSON object body without braces, e.g. "\"uid\":\"04A1...\"".
  void reportBlocked(Method m, const std::string& detailsJson);

  static const char* methodName(Method m);

private:
  LockoutManager() = default;
  LockoutManager(const LockoutManager&) = delete;
  LockoutManager& operator=(const LockoutManager&) = delete;
  struct Impl;
  Impl* m = nullptr;
};
