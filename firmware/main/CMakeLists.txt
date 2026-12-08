idf_component_register(SRCS "app_main.cpp" "app_zigbee.cpp" "drivers.c" "settings.c"
                       PRIV_INCLUDE_DIRS "." "${ESP_MATTER_PATH}/examples/common/utils")
target_compile_options(${COMPONENT_LIB} PRIVATE "-DCHIP_HAVE_CONFIG_H")
