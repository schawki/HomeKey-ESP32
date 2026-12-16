#pragma once
/**
 * @file FingerprintManager.hpp
 * @brief Grow R503 (and compatible R30x/R50x) fingerprint sensor on a UART.
 *
 * The sensor stores the enrolled fingers and does the matching itself; this
 * manager only polls it for a finger, asks it to search its library and
 * publishes the result as FINGERPRINT_EVENT / FINGERPRINT_SCAN, which the
 * automation engine exposes as the "Fingerprint" trigger.
 *
 * Security note: the sensor reports "match" over a plain UART link. Anyone who
 * can reach the wires could fake that answer, so the wires must stay out of
 * reach (behind a tamper-monitored cover).
 *
 * Settings live in their own NVS namespace; changes apply after a reboot.
 * Disabled by default.
 */
#include <cstdint>
#include <string>

class FingerprintManager {
public:
  struct Status {
    bool enabled = false;            // running state (set at boot)
    bool enabledAfterReboot = false; // stored setting
    uint8_t rxPin = 255;             // ESP32 RX  <- sensor TX
    uint8_t txPin = 255;             // ESP32 TX  -> sensor RX
    bool sensorFound = false;        // the sensor answered the handshake
    std::string error;               // start-up problem (pins, UART)
    int templateCount = -1;          // enrolled fingers (-1 = unknown)
    std::string lastResult;          // "match", "no_match"
    int lastId = -1;
    int lastScore = 0;
    uint32_t lastScanAgeS = 0;
  };

  static FingerprintManager& instance();

  /// Reads the settings and, if enabled, claims the pins and starts the task.
  void begin();

  /// Saves the settings (applied after a reboot). Returns an error message,
  /// empty on success.
  std::string saveSettings(bool enabled, uint8_t rxPin, uint8_t txPin);

  Status status();

private:
  FingerprintManager() = default;
  FingerprintManager(const FingerprintManager&) = delete;
  FingerprintManager& operator=(const FingerprintManager&) = delete;

  struct Impl;
  Impl* m = nullptr;
  void ensureImpl();
};
