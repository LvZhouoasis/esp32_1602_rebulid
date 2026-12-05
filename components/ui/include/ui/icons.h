#pragma once

// LCD 自定义字符图标（系统图标 / 电池分段图标）

#include <cstdint>

namespace SystemIcons {

// 按名字取图标点阵（WiFi/充电/箭头的 8 字节图案）
const uint8_t* getIcon(const char* iconName);

// 按电量百分比取电池左半格图案（5 档填充：空→满）
const uint8_t* getBatteryLeftIcon(const uint8_t& soc);
// 按电量百分比取电池右半格图案（3 档填充）
const uint8_t* getBatteryRightIcon(const uint8_t& soc);
// 这两个函数的图案合并成最后的电池图标的电量显示

} // namespace SystemIcons
