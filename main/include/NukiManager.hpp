#pragma once
/**
 * @file NukiManager.hpp
 * @brief Direct Bluetooth link to a Nuki smart lock (Smart Lock 3.0+ / Ultra).
 *
 * The reader registers itself on the lock as an "app" authorization (the Ultra
 * does not accept bridges), exactly like a phone running the Nuki app. It does
 * not poll the lock: it only connects when an action is requested (for example
 * by an automation rule after a valid HomeKey tap), sends it, reads the result
 * and lets the connection drop. Lock state for Home Assistant should come from
 * the lock's own Matter / MQTT integration.
 *
 * Everything that touches the Nuki library runs on this manager's own task;
 * other code only queues requests and reads a status snapshot.
 *
 * Only compiled in when the NimBLE host is enabled (ESP32-S3 builds).
 */

#include <cstdint>
#include <string>
#include "sdkconfig.h"

class MqttManager;

class NukiManager {
public:
  enum class Action : uint8_t { Unlock = 1, Lock = 2, Unlatch = 3, LockNGo = 4, LockNGoUnlatch = 5 };

  struct Status {
    bool supported = false;   // firmware built with Bluetooth
    bool enabled = false;     // running state (set at boot)
    bool enabledAfterReboot = false; // stored setting
    bool pinSet = false;      // Ultra / 5th gen security PIN stored
    bool paired = false;
    bool pairing = false;     // pairing mode currently running
    int rssi = 0;             // last beacon RSSI (0 = never seen)
    uint32_t lastBeaconAgeS = 0; // seconds since last beacon (0 = never)
    std::string bleAddress;
    std::string lastAction;   // e.g. "unlock"
    std::string lastResult;   // e.g. "success", "timeout", "notPaired"
    std::string lastSource;   // e.g. "automation", "web"
    uint32_t lastActionAgeS = 0;
    int lastErrorCode = -1;   // error code reported by the lock (-1 = none)
    std::string lastError;    // readable name of lastErrorCode, e.g. "not calibrated"
  };

  static NukiManager& instance();

  /// Reads settings from NVS and, if enabled, starts Bluetooth and the task.
  void begin(MqttManager* mqtt);

  /// Queues an action. Returns false if Nuki support is off, not paired or the
  /// queue is full. `source` and `suffix` are informational; the suffix is
  /// shown in the Nuki app's activity log (max 19 chars).
  bool requestAction(Action action, const char* source, const std::string& suffix = {});

  /// Starts pairing mode (60 s). The lock must be put in pairing mode too.
  bool startPairing();
  /// Removes the stored pairing data from this reader (not from the lock).
  bool unpair();

  /// Saves settings. `pin` is ignored when < 0 (keeps the stored PIN). Takes
  /// effect immediately for the PIN; enabling/disabling needs a reboot.
  bool saveSettings(bool enabled, int64_t pin);

  Status status();

  static const char* actionName(Action a);
  static bool actionFromName(const std::string& name, Action& out);

private:
  NukiManager() = default;
  NukiManager(const NukiManager&) = delete;
  NukiManager& operator=(const NukiManager&) = delete;

  struct Impl;
  Impl* m = nullptr;
  void ensureImpl();
};
