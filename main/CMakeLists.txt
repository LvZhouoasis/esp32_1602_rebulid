idf_component_register(SRCS "app_main.cpp" "power_policy.cpp"
                       INCLUDE_DIRS "."
                       REQUIRES logger battery_adc rgb_led buzzer button lcd_driver
                                config_store protocol frame_buffer
                                time_sync sleep_manager wifi_link tcp_stream
                                ui menu apps esp_pm memory_utils)
