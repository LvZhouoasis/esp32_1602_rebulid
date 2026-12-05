#pragma once

#include <cstdint>


struct RgbColor {
    uint8_t r;  // 红色分量 0~255
    uint8_t g;  // 绿色分量	0~255
    uint8_t b;  // 蓝色分量	0~255
    // 运算符重载
    bool operator==(const RgbColor& o) const { return r == o.r && g == o.g && b == o.b; } // 等号重载
    bool operator!=(const RgbColor& o) const { return !(*this == o); }  // 不等于号重载（判断当前灯颜色相不相同）
};

// 预定义颜色库 6 个常用颜色的常量
namespace RgbColors {
constexpr RgbColor Red{255, 0, 0};       // 红色
constexpr RgbColor Green{0, 255, 0};     // 绿色
constexpr RgbColor Blue{0, 0, 255};      // 蓝色
constexpr RgbColor Black{0, 0, 0};       // 灭灯（黑色）
constexpr RgbColor White{255, 255, 255}; // 白色
constexpr RgbColor Yellow{255, 180, 0};  // 黄色
} // namespace RgbColors

#define RGB_LED_GPIO 48   // DevKitC-1 板载灯 GPIO48

void rgbLedInit();  // 初始化函数
void rgbLedSetColor(RgbColor color);  // 设置颜色（结构体版）
void rgbLedSetColor(uint8_t r, uint8_t g, uint8_t b); //设置颜色（三参数版）
void rgbLedSetBrightness(uint8_t brightness);  // 设置亮度