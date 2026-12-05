idf_component_register(SRCS "buzzer.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES logger esp_driver_ledc freertos
                       PRIV_REQUIRES esp_timer)
