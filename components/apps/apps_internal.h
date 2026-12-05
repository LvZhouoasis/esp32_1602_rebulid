#pragma once

/**
 * @file apps_internal.h
 * @brief apps 组件内部共享：时间常量与毫秒时基（不对外导出）。
 */

#include <cstdint>

#include "esp_timer.h"

#ifndef FIRST_TIME_DELAY
#define FIRST_TIME_DELAY 200
#endif

#ifndef BUTTON_DEBOUNCE_DELAY
#define BUTTON_DEBOUNCE_DELAY 150
#endif

/** @brief 毫秒时基 */
inline uint32_t appsMillisNow()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}
