#include "battery_adc.h"

#include "logger.h"

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace {

BatteryAdcConfig s_cfg;
adc_oneshot_unit_handle_t s_adcHandle = nullptr;
adc_cali_handle_t s_caliHandle = nullptr;
adc_channel_t s_channel{};
adc_unit_t s_unit{};
bool s_initialized = false;
bool s_calibrated = false;
uint32_t s_lastVoltageMv = 0;
// adc_oneshot 非线程安全：状态栏/设置页可能从不同任务读
SemaphoreHandle_t s_lock = nullptr;

} // namespace

void batteryAdcInit(const BatteryAdcConfig& cfg)
{
    if (s_initialized) return;

    s_cfg = cfg;
    if (s_lock == nullptr) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == nullptr) {
            LOG_BATTERY_ERROR("mutex creation failed");
            return;
        }
    }

    if (adc_oneshot_io_to_channel(cfg.gpio_num, &s_unit, &s_channel) != ESP_OK) {
        LOG_BATTERY_ERROR("GPIO%d is not a valid ADC pin", cfg.gpio_num);
        return;
    }

    adc_oneshot_unit_init_cfg_t unitCfg = {};
    unitCfg.unit_id = s_unit;
    if (adc_oneshot_new_unit(&unitCfg, &s_adcHandle) != ESP_OK) {
        LOG_BATTERY_ERROR("adc_oneshot_new_unit failed");
        return;
    }

    adc_oneshot_chan_cfg_t chanCfg = {};
    chanCfg.atten = ADC_ATTEN_DB_12;
    chanCfg.bitwidth = ADC_BITWIDTH_12;
    if (adc_oneshot_config_channel(s_adcHandle, s_channel, &chanCfg) != ESP_OK) {
        LOG_BATTERY_ERROR("adc_oneshot_config_channel failed");
        adc_oneshot_del_unit(s_adcHandle);  // 失败回滚，允许重试
        s_adcHandle = nullptr;
        return;
    }

    adc_cali_curve_fitting_config_t caliCfg = {};
    caliCfg.unit_id = s_unit;
    caliCfg.chan = s_channel;
    caliCfg.atten = ADC_ATTEN_DB_12;
    caliCfg.bitwidth = ADC_BITWIDTH_12;
    if (adc_cali_create_scheme_curve_fitting(&caliCfg, &s_caliHandle) == ESP_OK) {
        s_calibrated = true;
    } else {
        LOG_BATTERY_WARN("ADC calibration unavailable, using raw estimate");
    }

    s_initialized = true;
    LOG_BATTERY_INFO("Battery ADC initialized on GPIO%d (divider %.1f)",
                     cfg.gpio_num, (double)cfg.divider_ratio);
}

uint32_t batteryAdcReadVoltageMv()
{
    if (!s_initialized) return s_lastVoltageMv;
    if (s_lock == nullptr) return s_lastVoltageMv;

    xSemaphoreTake(s_lock, portMAX_DELAY);

    const int samples = 8;
    uint32_t mvSum = 0;
    int valid = 0;
    for (int i = 0; i < samples; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adcHandle, s_channel, &raw) != ESP_OK) continue;

        uint32_t pinMv = 0;
        if (s_calibrated) {
            int caliMv = 0;
            if (adc_cali_raw_to_voltage(s_caliHandle, raw, &caliMv) != ESP_OK || caliMv <= 0) continue;
            pinMv = (uint32_t)caliMv;
        } else {
            pinMv = (uint32_t)raw * 3300 / 4095;
        }
        if (pinMv == 0) continue; // ADC2 与 WiFi 冲突时读 0，丢弃该样本

        mvSum += pinMv;
        valid++;
    }
    if (valid == 0) {
        xSemaphoreGive(s_lock);
        return s_lastVoltageMv;
    }

    s_lastVoltageMv = (uint32_t)((mvSum / valid) * s_cfg.divider_ratio);
    xSemaphoreGive(s_lock);
    return s_lastVoltageMv;
}

uint8_t batteryAdcReadPercent()
{
    uint32_t mv = batteryAdcReadVoltageMv();
    if (mv == 0) return 0;
    if (mv >= s_cfg.full_mv) return 100;
    if (mv <= s_cfg.empty_mv) return 0;
    return (uint8_t)((mv - s_cfg.empty_mv) * 100 / (s_cfg.full_mv - s_cfg.empty_mv));
}

bool batteryAdcIsCharging()
{
    // 启发式：先刷新读数；电压接近满电则可能在充电（简化实现）
    return batteryAdcReadVoltageMv() >= 4100;
}
