idf_component_register(SRCS "lcd_driver.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES logger esp_driver_gpio esp_driver_ledc freertos
                       PRIV_REQUIRES esp_timer)
