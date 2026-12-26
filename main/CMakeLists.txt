idf_component_register(
    SRCS "main.c" "lv_font_montserrat_14_cyr.c"
    INCLUDE_DIRS ""
    REQUIRES esp_lcd driver esp_driver_i2s esp_lvgl_port lvgl esp-captive-portal esp_lcd_touch esp_lcd_touch_xpt2046
    PRIV_REQUIRES nvs_flash esp_wifi esp_event esp_netif esp_http_server esp_http_client
)

set_source_files_properties(lv_font_montserrat_14_cyr.c PROPERTIES
    COMPILE_DEFINITIONS "LV_LVGL_H_INCLUDE_SIMPLE=1"
)
