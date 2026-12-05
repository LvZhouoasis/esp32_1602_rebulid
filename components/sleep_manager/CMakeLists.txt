idf_component_register(SRCS "sleep_manager.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES logger button lcd_driver rgb_led buzzer time_sync esp_system freertos
                       PRIV_REQUIRES esp_driver_gpio esp_hw_support)
