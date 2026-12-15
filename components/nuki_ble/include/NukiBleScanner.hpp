#pragma once
/**
 * @file NukiBleScanner.hpp
 * @brief Passive BLE advertisement scanner feeding the Nuki BLE library.
 *
 * Written for HomeKey-ESP32 (MIT). Scans passively (no scan requests, so it
 * costs the lock nothing), keeps no result list in RAM and forwards every
 * advertisement to the subscribers. The Nuki library pauses scanning while it
 * holds a connection to the lock.
 */

#include <atomic>
#include <vector>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "BleInterfaces.h"

class NukiBleScanner : public BleScanner::Publisher, private NimBLEScanCallbacks {
public:
  NukiBleScanner();
  ~NukiBleScanner() override;

  /// Initialises NimBLE (if needed) and starts a continuous passive scan.
  void begin(const char* deviceName);

  void subscribe(BleScanner::Subscriber* subscriber) override;
  void unsubscribe(BleScanner::Subscriber* subscriber) override;
  void enableScanning(bool enable) override;

  /// Restarts the scan if NimBLE stopped it (called periodically).
  void keepAlive();

private:
  void onResult(const NimBLEAdvertisedDevice* advertisedDevice) override;
  void onScanEnd(const NimBLEScanResults& results, int reason) override;
  void startScan();

  std::vector<BleScanner::Subscriber*> m_subscribers;
  SemaphoreHandle_t m_mutex = nullptr;
  std::atomic<bool> m_enabled{true};
  std::atomic<bool> m_started{false};
};
