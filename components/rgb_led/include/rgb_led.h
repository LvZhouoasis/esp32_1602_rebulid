#pragma once

#include <cstdint>

/**
 * @file rgb_led.h
 * @brief SK6812/WS2812 单灯珠驱动（原生 RMT TX，零外部依赖）
 *
 * 线程安全：所有 API 内部加锁，可从任意任务调用。
 */

struct RgbColor {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    bool operator==(const RgbColor& o) const { return r == o.r && g == o.g && b == o.b; }
    bool operator!=(const RgbColor& o) const { return !(*this == o); }
};

namespace RgbColors {
constexpr RgbColor Red{255, 0, 0};       // Red
constexpr RgbColor Green{0, 255, 0};     // Green
constexpr RgbColor Blue{0, 0, 255};
constexpr RgbColor Black{0, 0, 0};
constexpr RgbColor White{255, 255, 255}; // White
constexpr RgbColor Yellow{255, 180, 0};  // Yellow
constexpr RgbColor Cyan{0, 200, 255};    // Cyan (TCP streaming)
} // namespace RgbColors

#define RGB_LED_GPIO 48   // DevKitC-1 板载灯 GPIO48（产品板为 GPIO8）

void rgbLedInit();
void rgbLedSetColor(RgbColor color);
void rgbLedSetColor(uint8_t r, uint8_t g, uint8_t b);
void rgbLedSetBrightness(uint8_t brightness);
