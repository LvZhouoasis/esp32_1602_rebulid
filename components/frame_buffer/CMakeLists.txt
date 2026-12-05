idf_component_register(SRCS "frame_buffer.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES protocol logger
                       PRIV_REQUIRES esp_timer)
