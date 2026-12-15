# Nuki BLE support (NukiBleEsp32 library + passive scanner).
# Built for ESP32-S3 only (Bluetooth/NimBLE is enabled in sdkconfig.defaults.esp32s3
# and esp-nimble-cpp is only pulled for that target). The decision uses
# IDF_TARGET because Kconfig values are not available while component
# requirements are being resolved.
idf_build_get_property(nuki_target IDF_TARGET)
if(nuki_target STREQUAL "esp32s3")
  idf_component_register(
    SRCS "src/NukiBle.cpp" "src/NukiLock.cpp" "src/NukiLockUtils.cpp"
         "src/NukiUtils.cpp" "src/Crc16.cpp" "src/NukiBleScanner.cpp"
    INCLUDE_DIRS "include"
    REQUIRES arduino-esp32 esp-nimble-cpp libsodium mbedtls)
  target_compile_definitions(${COMPONENT_LIB} PUBLIC
    NUKI_USE_LATEST_NIMBLE
    NUKI_ALT_CONNECT
    NUKI_NO_WDT_RESET
    NUKI_MUTEX_RECURSIVE
    NUKI_64BIT_TIME)
  target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-function -Wno-error)
else()
  idf_component_register()
endif()
