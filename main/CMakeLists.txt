idf_component_register(
    SRCS main.c
    INCLUDE_DIRS .
    PRIV_REQUIRES usb fatfs vfs esp_timer nvs_flash)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error=cpp -Wno-deprecated-declarations)
