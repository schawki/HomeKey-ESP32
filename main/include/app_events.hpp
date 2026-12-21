#pragma once
#include "esp_event.h"

ESP_EVENT_DECLARE_BASE(LOCK_EVENT);
enum {
    LOCK_STATE_CHANGED,
    LOCK_UPDATE_STATE,
    LOCK_TARGET_STATE_CHANGED,
    LOCK_OVERRIDE_STATE,
};

ESP_EVENT_DECLARE_BASE(NFC_EVENT);
enum {
    NFC_TAP_EVENT,
    NFC_STATUS_CHANGED,
};

ESP_EVENT_DECLARE_BASE(HK_EVENT);
enum {
    HK_INTERNAL_EVENT,
};

ESP_EVENT_DECLARE_BASE(HW_EVENT);
enum {
    HW_ACTION,
    HW_ALT_ACTION,
    HW_CONFIG_CHANGED,
};

ESP_EVENT_DECLARE_BASE(MQTT_EVENT);
enum {
    MQTT_STATUS_CHANGED,
};

// ETH_EVENT is taken by esp_eth (esp_eth_com.h), hence the APP_ prefix.
ESP_EVENT_DECLARE_BASE(ETH_APP_EVENT);
enum {
    ETH_STARTED,
    ETH_GOT_IP,
    ETH_LOST_IP,
    ETH_DISCONNECTED,
    ETH_STOPPED,
};

ESP_EVENT_DECLARE_BASE(KEYPAD_EVENT);
enum {
    KEYPAD_CODE_ENTERED,
    KEYPAD_DOORBELL,
};

ESP_EVENT_DECLARE_BASE(FINGERPRINT_EVENT);
enum {
    FINGERPRINT_SCAN,
};

ESP_EVENT_DECLARE_BASE(LOCKOUT_EVENT);
enum {
    LOCKOUT_CHANGED,   // lockout / tamper / suspension state changed (no payload)
    LOCKOUT_ATTEMPT,   // an opening was refused (payload: JSON text)
};

ESP_EVENT_DECLARE_BASE(DIRECTORY_EVENT);
enum {
    DIRECTORY_ACCESS,  // an opening was decided by the directory (payload: JSON text)
};
