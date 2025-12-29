idf_component_register(SRCS "ESP32.c" "ESP32.c"
                    INCLUDE_DIRS "."
                    REQUIRES nvs_flash esp_wifi esp_http_server driver esp_event mqtt)