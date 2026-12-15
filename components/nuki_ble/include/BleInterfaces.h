#pragma once
/**
 * @file BleInterfaces.h
 * @brief Minimal scanner interfaces expected by the NukiBleEsp32 library.
 *
 * Written for HomeKey-ESP32 (MIT). The NukiBleEsp32 library only needs a
 * publisher that forwards BLE advertisements to subscribers and can pause
 * scanning while it holds a connection; this header declares exactly that.
 */

#include <NimBLEDevice.h>

namespace BleScanner {

class Subscriber {
public:
  virtual ~Subscriber() = default;
  virtual void onResult(const NimBLEAdvertisedDevice* advertisedDevice) = 0;
};

class Publisher {
public:
  virtual ~Publisher() = default;
  virtual void subscribe(Subscriber* subscriber) = 0;
  virtual void unsubscribe(Subscriber* subscriber) = 0;
  virtual void enableScanning(bool enable) = 0;
};

} // namespace BleScanner
