#pragma once

#include <cstdint>

/**
 * @file battery_adc.h
 * @brief ADC 电阻分压粗测锂电池电压与电量百分比
 *
 * 硬件：BAT+ ──[R1 100k]──┬──[R2 100k]── GND，中点接 GPIO(默认14, ADC2_CH3)。
 * 精度约 ±10%，足够状态栏显示。
 */

struct BatteryAdcConfig {
    int gpio_num = 14;          ///< 分压中点 GPIO
    float divider_ratio = 2.0f; ///< 分压比 (R1+R2)/R2
    uint16_t full_mv = 4200;    ///< 满电电压
    uint16_t empty_mv = 3000;   ///< 空电截止电压
};

void batteryAdcInit(const BatteryAdcConfig& cfg = {});
uint32_t batteryAdcReadVoltageMv();
uint8_t batteryAdcReadPercent();
bool batteryAdcIsCharging();
