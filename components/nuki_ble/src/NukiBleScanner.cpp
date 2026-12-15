#include "NukiBleScanner.hpp"
#include <algorithm>
#include "esp_log.h"

static const char* TAG = "NukiBleScanner";

NukiBleScanner::NukiBleScanner() { m_mutex = xSemaphoreCreateMutex(); }

NukiBleScanner::~NukiBleScanner() {
  if (NimBLEDevice::isInitialized()) {
    NimBLEDevice::getScan()->stop();
  }
  if (m_mutex) vSemaphoreDelete(m_mutex);
}

void NukiBleScanner::begin(const char* deviceName) {
  if (!NimBLEDevice::isInitialized()) {
    NimBLEDevice::init(deviceName);
  }
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setCallbacks(*this, true);  // every advertisement, the lib tracks beacons
  scan->setActiveScan(false);       // passive: never send scan requests
  scan->setDuplicateFilter(0);
  scan->setMaxResults(0);           // keep nothing in RAM, callbacks only
  scan->setInterval(40);
  scan->setWindow(40);
  m_started = true;
  startScan();
}

void NukiBleScanner::startScan() {
  if (!m_started || !m_enabled) return;
  NimBLEScan* scan = NimBLEDevice::getScan();
  if (!scan->isScanning()) {
    if (!scan->start(0, false, true)) {
      ESP_LOGW(TAG, "Could not start BLE scan");
    }
  }
}

void NukiBleScanner::keepAlive() { startScan(); }

void NukiBleScanner::subscribe(BleScanner::Subscriber* subscriber) {
  xSemaphoreTake(m_mutex, portMAX_DELAY);
  if (std::find(m_subscribers.begin(), m_subscribers.end(), subscriber) == m_subscribers.end()) {
    m_subscribers.push_back(subscriber);
  }
  xSemaphoreGive(m_mutex);
}

void NukiBleScanner::unsubscribe(BleScanner::Subscriber* subscriber) {
  xSemaphoreTake(m_mutex, portMAX_DELAY);
  m_subscribers.erase(std::remove(m_subscribers.begin(), m_subscribers.end(), subscriber),
                      m_subscribers.end());
  xSemaphoreGive(m_mutex);
}

void NukiBleScanner::enableScanning(bool enable) {
  m_enabled = enable;
  if (!m_started) return;
  if (enable) {
    startScan();
  } else {
    NimBLEDevice::getScan()->stop();
  }
}

void NukiBleScanner::onResult(const NimBLEAdvertisedDevice* advertisedDevice) {
  if (xSemaphoreTake(m_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return;
  for (auto* s : m_subscribers) {
    s->onResult(advertisedDevice);
  }
  xSemaphoreGive(m_mutex);
}

void NukiBleScanner::onScanEnd(const NimBLEScanResults&, int reason) {
  ESP_LOGD(TAG, "Scan ended (reason %d)", reason);
  // Restarted from keepAlive() so we never restart from inside the host task.
}
