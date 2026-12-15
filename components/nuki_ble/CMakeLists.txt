# Nuki BLE support (NukiBleEsp32 library + passive scanner).
# Only built when the NimBLE host is enabled (see sdkconfig.defaults.esp32s3);
# on other targets the component is empty and the firmware has no Nuki support.
if(CONFIG_BT_NIMBLE_ENABLED)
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
