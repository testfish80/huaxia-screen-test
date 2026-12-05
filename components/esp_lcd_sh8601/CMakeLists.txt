# esp_lcd_sh8601 - vendored from espressif/esp_lcd_sh8601 v2.0.1
# (ESP Component Registry, Apache-2.0; see license.txt).
# Vendored so this test program builds offline. The upstream CMakeLists
# pulls in `cmake_utilities` only for the version macros; those are
# hardcoded here instead (v2.0.1).
idf_component_register(SRCS "esp_lcd_sh8601.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES "driver"
                       REQUIRES "esp_lcd")

target_compile_definitions(${COMPONENT_LIB} PUBLIC
    ESP_LCD_SH8601_VER_MAJOR=2
    ESP_LCD_SH8601_VER_MINOR=0
    ESP_LCD_SH8601_VER_PATCH=1)
