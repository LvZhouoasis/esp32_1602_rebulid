#pragma once

#include <cstdint>

/*ADC（Analog-to-Digital Converter，模数转换器）= 把电压翻译成数字*/
/*
BAT+ ──[100kΩ]──┬──[100kΩ]── GND
                │
            GPIO14（ADC 读这）

两个等值电阻把电压减半：电池 4.2V → 引脚处 2.1（安全范围）。软件读到 2.1V 后乘 2 还原真实电压
*/
struct BatteryAdcConfig {
    int gpio_num = 14;          // 分压中点 GPIO
    float divider_ratio = 2.0f; // 分压比 (R1+R2)/R2（两个 100kΩ = 2 倍）
    uint16_t full_mv = 4200;    // 满电电压
    uint16_t empty_mv = 3000;   // 空电截止电压
};

void batteryAdcInit(const BatteryAdcConfig& cfg = {}); // 初始化配置函数
uint32_t batteryAdcReadVoltageMv();  // 读电池电压（毫伏）
uint8_t batteryAdcReadPercent(); // 读电量百分比 0~100
bool batteryAdcIsCharging();  // 查看是否在充电状态
