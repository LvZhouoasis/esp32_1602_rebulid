idf_component_register(SRCS "config_store.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES logger esp_system
                       PRIV_REQUIRES nvs_flash)
