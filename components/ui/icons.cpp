#include "ui/icons.h"

#include <cstring>

namespace {

// WiFi 图标（状态栏 WiFi 信号）
const uint8_t wifiIcon[] = {0x0E, 0x11, 0x00, 0x04, 0x0A, 0x00, 0x00, 0x04};

// 电源（DC）图标
const uint8_t dcIconLeft[]  = {0x00, 0x00, 0x00, 0x00, 0x0F, 0x00, 0x00, 0x00};
const uint8_t dcIconRight[] = {0x00, 0x00, 0x0C, 0x1F, 0x1C, 0x1F, 0x0C, 0x00};

// 充电图标（充电中（闪电））
const uint8_t batteryChargingIcon[] = {0x00, 0x02, 0x04, 0x0C, 0x1F, 0x06, 0x04, 0x08};

// 电池左半格（0~4 格填充）
const uint8_t batteryLeft0Icon[] = {0x00, 0x0F, 0x10, 0x10, 0x10, 0x10, 0x0F, 0x00};
const uint8_t batteryLeft1Icon[] = {0x00, 0x0F, 0x18, 0x18, 0x18, 0x18, 0x0F, 0x00};
const uint8_t batteryLeft2Icon[] = {0x00, 0x0F, 0x1C, 0x1C, 0x1C, 0x1C, 0x0F, 0x00};
const uint8_t batteryLeft3Icon[] = {0x00, 0x0F, 0x1E, 0x1E, 0x1E, 0x1E, 0x0F, 0x00};
const uint8_t batteryLeft4Icon[] = {0x00, 0x0F, 0x1F, 0x1F, 0x1F, 0x1F, 0x0F, 0x00};

// 电池右半格（0~2 格填充）
const uint8_t batteryRight0Icon[] = {0x00, 0x18, 0x04, 0x05, 0x05, 0x04, 0x18, 0x00};
const uint8_t batteryRight1Icon[] = {0x00, 0x18, 0x14, 0x15, 0x15, 0x14, 0x18, 0x00};
const uint8_t batteryRight2Icon[] = {0x00, 0x18, 0x1C, 0x1D, 0x1D, 0x1C, 0x18, 0x00};

} // namespace

namespace SystemIcons {

// 用名字找图标点阵
const uint8_t* getIcon(const char* iconName)
{
    if (iconName == nullptr) {return nullptr;}
    if (std::strcmp(iconName, "wifi") == 0) return wifiIcon;
    if (std::strcmp(iconName, "battery_charging") == 0) return batteryChargingIcon;
    if (std::strcmp(iconName, "dc_left") == 0) return dcIconLeft;
    if (std::strcmp(iconName, "dc_right") == 0) return dcIconRight;
    return nullptr;
}

// 根据电量获取电池左半格图标（5 档填充：空→满）
const uint8_t* getBatteryLeftIcon(const uint8_t& soc)
{
    if (soc >= 56) return batteryLeft4Icon;
    if (soc >= 42) return batteryLeft3Icon;
    if (soc >= 28) return batteryLeft2Icon;
    if (soc >= 14) return batteryLeft1Icon;
    return batteryLeft0Icon;
}

// 根据电量获取电池右半格图标（3 档填充）
const uint8_t* getBatteryRightIcon(const uint8_t& soc)
{
    if (soc >= 84) return batteryRight2Icon;
    if (soc >= 70) return batteryRight1Icon;
    return batteryRight0Icon;
}

} // namespace SystemIcons
