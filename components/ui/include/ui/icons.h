#pragma once

/**
 * @file icons.h
 * @brief LCD 自定义字符图标（系统图标 / 电池分段图标）
 *
 * 仅保留有实际调用面的图标（BUG-22：声明与实现已对齐）：
 *  - iconsGet 名称："wifi" / "battery_charging" / "dc_left" / "dc_right"
 *  - 电池左右分段图标按 SOC 百分比选取
 * 风向图标（WindIcons）与天气图标（WeatherIcons）为死代码（BUG-25），已删除。
 */

#include <cstdint>

/**
 * @brief 按名称取图标字模（8 字节自定义字符）
 * @param iconName "wifi" / "battery_charging" / "dc_left" / "dc_right"
 * @return 字模指针；未知名或 nullptr 返回 nullptr
 */
const uint8_t* iconsGet(const char* iconName);

/**
 * @brief 电池左半格图标（5 档填充）
 * @param soc 电量百分比 0~100
 */
const uint8_t* iconsGetBatteryLeft(const uint8_t& soc);

/**
 * @brief 电池右半格图标（3 档填充）
 * @param soc 电量百分比 0~100
 */
const uint8_t* iconsGetBatteryRight(const uint8_t& soc);
