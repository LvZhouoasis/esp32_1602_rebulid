#include "rgb_led.h"

#include "logger.h"

#include "driver/rmt_tx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace {

// 10MHz 分辨率 → 1 tick = 100ns（WS2812/SK6812 时序）
constexpr uint32_t kResolutionHz = 10 * 1000 * 1000;
constexpr uint16_t kT0H = 3;   // 300ns
constexpr uint16_t kT0L = 9;   // 900ns
constexpr uint16_t kT1H = 6;   // 600ns
constexpr uint16_t kT1L = 6;   // 600ns
constexpr uint16_t kResetTicks = 1000; // 100µs 低电平复位

rmt_channel_handle_t s_txChan = nullptr;
rmt_encoder_handle_t s_copyEncoder = nullptr;
SemaphoreHandle_t s_mutex = nullptr;
RgbColor s_color{0, 0, 0};
uint8_t s_brightness = 128;
bool s_ready = false;

void sendFrame(RgbColor color, uint8_t brightness)
{
    if (!s_ready) return;

    const uint8_t g = (uint8_t)((color.g * (uint16_t)brightness) / 255);
    const uint8_t r = (uint8_t)((color.r * (uint16_t)brightness) / 255);
    const uint8_t b = (uint8_t)((color.b * (uint16_t)brightness) / 255);
    const uint8_t grb[3] = {g, r, b};

    rmt_symbol_word_t symbols[25];
    int n = 0;
    for (uint8_t byte : grb) {
        for (int bit = 7; bit >= 0; --bit) {
            const bool one = (byte >> bit) & 0x01;
            symbols[n].level0 = 1;
            symbols[n].duration0 = one ? kT1H : kT0H;
            symbols[n].level1 = 0;
            symbols[n].duration1 = one ? kT1L : kT0L;
            ++n;
        }
    }
    symbols[n].level0 = 0;
    symbols[n].duration0 = kResetTicks;
    symbols[n].level1 = 0;
    symbols[n].duration1 = 1;
    ++n;

    rmt_transmit_config_t txCfg = {};
    if (rmt_transmit(s_txChan, s_copyEncoder, symbols, sizeof(symbols[0]) * n, &txCfg) != ESP_OK) {
        LOG_RGB_ERROR("RMT transmit failed");
    }
    rmt_tx_wait_all_done(s_txChan, 100);
}

void applyState()
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    sendFrame(s_color, s_brightness);
    xSemaphoreGive(s_mutex);
}

} // namespace

void rgbLedInit()
{
    if (s_ready) {
        return;  // 幂等：重复初始化不重建 mutex/RMT 通道
    }
    s_mutex = xSemaphoreCreateMutex();

    rmt_tx_channel_config_t chanCfg = {};
    chanCfg.gpio_num = (gpio_num_t)RGB_LED_GPIO;
    chanCfg.clk_src = RMT_CLK_SRC_DEFAULT;
    chanCfg.resolution_hz = kResolutionHz;
    chanCfg.mem_block_symbols = 64;
    chanCfg.trans_queue_depth = 4;
    if (rmt_new_tx_channel(&chanCfg, &s_txChan) != ESP_OK) {
        LOG_RGB_ERROR("RMT TX channel create failed on GPIO%d", RGB_LED_GPIO);
        vSemaphoreDelete(s_mutex);
        s_mutex = nullptr;
        return;
    }

    rmt_copy_encoder_config_t encCfg = {};
    if (rmt_new_copy_encoder(&encCfg, &s_copyEncoder) != ESP_OK) {
        LOG_RGB_ERROR("RMT copy encoder create failed");
        rmt_del_channel(s_txChan);
        s_txChan = nullptr;
        vSemaphoreDelete(s_mutex);
        s_mutex = nullptr;
        return;
    }
    if (rmt_enable(s_txChan) != ESP_OK) {
        LOG_RGB_ERROR("RMT enable failed");
        rmt_del_encoder(s_copyEncoder);
        s_copyEncoder = nullptr;
        rmt_del_channel(s_txChan);
        s_txChan = nullptr;
        vSemaphoreDelete(s_mutex);
        s_mutex = nullptr;
        return;
    }

    s_ready = true;
    s_color = RgbColors::Blue;
    s_brightness = 128;
    applyState();
    LOG_RGB_INFO("RGB LED initialized on GPIO%d", RGB_LED_GPIO);
}

void rgbLedSetColor(RgbColor color)
{
    if (!s_ready || s_mutex == nullptr) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    const bool changed = (color != s_color);
    s_color = color;
    if (changed) sendFrame(s_color, s_brightness);
    xSemaphoreGive(s_mutex);
}

void rgbLedSetColor(uint8_t r, uint8_t g, uint8_t b)
{
    rgbLedSetColor(RgbColor{r, g, b});
}

void rgbLedSetBrightness(uint8_t brightness)
{
    if (!s_ready || s_mutex == nullptr) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    const bool changed = (brightness != s_brightness);
    s_brightness = brightness;
    if (changed) sendFrame(s_color, s_brightness);
    xSemaphoreGive(s_mutex);
}
