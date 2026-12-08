idf_component_register(SRCS "main.c" "light.c" "link.c" "ota.c" "protocol.c"
    "upstream/vscp-firmware-level2.c" "upstream/vscp-firmware-helper.c"
    INCLUDE_DIRS "." "upstream"
    PRIV_REQUIRES esp_adc esp_wifi esp_event esp_netif nvs_flash esp_driver_gpio
                  esp_http_client app_update esp_app_format
                  esp_timer esp_hw_support mbedtls lwip)
