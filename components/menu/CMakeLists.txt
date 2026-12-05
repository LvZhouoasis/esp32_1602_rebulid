idf_component_register(SRCS "menu.cpp" "menu_navigator.cpp" "status_bar_renderer.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES logger lcd_driver button buzzer ui battery_adc wifi_link time_sync
                                tcp_stream sleep_manager freertos esp_timer esp_netif)
