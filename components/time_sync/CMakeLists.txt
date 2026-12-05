idf_component_register(SRCS "time_sync.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES logger esp_netif lwip esp_system freertos
                       PRIV_REQUIRES esp_timer esp_hw_support soc)
