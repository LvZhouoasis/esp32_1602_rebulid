idf_component_register(SRCS "apps.cpp" "clock.cpp" "pomodoro.cpp" "setting.cpp" "about.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES menu ui logger lcd_driver button buzzer config_store battery_adc wifi_link time_sync sleep_manager esp_system freertos esp_timer
                       PRIV_REQUIRES esp_netif)

# 从项目根 version.txt 注入版本宏
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../../version.txt" _ver_lines)
foreach(_line IN LISTS _ver_lines)
    if(_line MATCHES "^Firmware version: *(.+)$")
        set(PROJECT_VERSION_STR "${CMAKE_MATCH_1}")
    elseif(_line MATCHES "^Build version: *(.+)$")
        set(BUILD_VERSION_STR "${CMAKE_MATCH_1}")
    elseif(_line MATCHES "^Build time: *(.+)$")
        set(BUILD_TIMESTAMP_STR "${CMAKE_MATCH_1}")
    endif()
endforeach()
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    PROJECT_VERSION="${PROJECT_VERSION_STR}"
    BUILD_VERSION="${BUILD_VERSION_STR}"
    BUILD_TIMESTAMP="${BUILD_TIMESTAMP_STR}")
