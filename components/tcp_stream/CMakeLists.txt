idf_component_register(SRCS "tcp_stream.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES logger frame_buffer freertos lwip esp_netif
                       PRIV_REQUIRES esp_timer)
