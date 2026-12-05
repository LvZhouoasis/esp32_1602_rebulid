idf_component_register(SRCS "wifi_link.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES logger esp_wifi esp_netif esp_event nvs_flash freertos
                       PRIV_REQUIRES esp_timer)
