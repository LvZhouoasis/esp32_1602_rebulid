idf_component_register(SRCS "button.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES logger esp_driver_gpio freertos
                       PRIV_REQUIRES esp_timer)
