#include "battery_adc.h"

#include "logger.h"

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace {

BatteryAdcConfig s_cfg;  // 保存配置的变量
adc_oneshot_unit_handle_t s_adcHandle = nullptr;  // 	ADC 单次采样句柄
adc_cali_handle_t s_caliHandle = nullptr; // ADC 校准句柄（把原始读数换算成毫伏）
adc_channel_t s_channel{};  // ADC 通道号（读的通道）
adc_unit_t s_unit{}; // ADC 单元号，有两个 ADC（ADC1/ADC2）
bool s_initialized = false;  // 初始化状态
bool s_calibrated = false;   // 校准计算状态
uint32_t s_lastVoltageMv = 0;  // 上次读数缓存
// adc_oneshot 非线程安全：状态栏/设置页可能从不同任务读
SemaphoreHandle_t s_lock = nullptr;  // 存放锁的变量

} // namespace

// 电池ADC初始化函数
void batteryAdcInit(const BatteryAdcConfig& cfg)
{
    if (s_initialized) return;  // 不重复初始化

    s_cfg = cfg;   // 保存配置
    if (s_lock == nullptr) {s_lock = xSemaphoreCreateMutex();}  // 造锁

    if (adc_oneshot_io_to_channel(cfg.gpio_num, &s_unit, &s_channel) != ESP_OK) { // 转换GPIO到ADC通道，并且存放通道和单元号
        LOG_BATTERY_ERROR("GPIO%d is not a valid ADC pin", cfg.gpio_num);
        return;
    }

    adc_oneshot_unit_init_cfg_t unitCfg = {};  // 单元其他配置默认
    unitCfg.unit_id = s_unit;  // 设置单元号
    // "开通 ADC2 这个硬件"——拿到句柄 s_adcHandle。oneshot = 单次采样模式（读一次给一个值）
    if (adc_oneshot_new_unit(&unitCfg, &s_adcHandle) != ESP_OK) {
        LOG_BATTERY_ERROR("adc_oneshot_new_unit failed");
        return;
    }

    adc_oneshot_chan_cfg_t chanCfg = {};   // ADC通道配置默认
    chanCfg.atten = ADC_ATTEN_DB_12;     // 衰减 12dB
    chanCfg.bitwidth = ADC_BITWIDTH_12;  // 12 位精度
    // 配置通道
    if (adc_oneshot_config_channel(s_adcHandle, s_channel, &chanCfg) != ESP_OK) {
        LOG_BATTERY_ERROR("adc_oneshot_config_channel failed");
        adc_oneshot_del_unit(s_adcHandle);  // 失败回滚，允许重试
        s_adcHandle = nullptr;
        return;
    }

    adc_cali_curve_fitting_config_t caliCfg = {}; // ADC校准器配置
    caliCfg.unit_id = s_unit;   // 设置单元号
    caliCfg.chan = s_channel;   // 设置通道
    caliCfg.atten = ADC_ATTEN_DB_12;  // 设置衰减
    caliCfg.bitwidth = ADC_BITWIDTH_12;  // 设置精度
    // 建校准器（关键）
    if (adc_cali_create_scheme_curve_fitting(&caliCfg, &s_caliHandle) == ESP_OK) {s_calibrated = true;}
    else {LOG_BATTERY_WARN("ADC calibration unavailable, using raw estimate");}

    s_initialized = true;
    LOG_BATTERY_INFO("Battery ADC initialized on GPIO%d (divider %.1f)",
                     cfg.gpio_num, (double)cfg.divider_ratio);
}

uint32_t batteryAdcReadVoltageMv()
{
    if (!s_initialized) return s_lastVoltageMv;   // 初始化失败直接返回上次缓存值
    if (s_lock == nullptr) return s_lastVoltageMv;  // 锁没有创建好也直接返回

    xSemaphoreTake(s_lock, portMAX_DELAY);  // 上锁

    const int samples = 8;  // 取样次数（用于求出平均值）
    uint32_t mvSum = 0;   // 8 次采样的电压总和
    int valid = 0;   // 有效样本计数，即成功读到的次数（有的样本被丢弃）
    for (int i = 0; i < samples; i++) {
        int raw = 0;  // ADC 原始读数——0~4095 的数字
        if (adc_oneshot_read(s_adcHandle, s_channel, &raw) != ESP_OK) continue;

        uint32_t pinMv = 0;  // 引脚处的电压
        if (s_calibrated) {  // 校准状态就绪（校准器已创建）
            int caliMv = 0;  // 校准后的电压
            if (adc_cali_raw_to_voltage(s_caliHandle, raw, &caliMv) != ESP_OK || caliMv <= 0) continue;   // 校准失败或电压为负数，丢弃该样本
            pinMv = (uint32_t)caliMv;  // 保存校准后的电压
        }
        // 硬件有可能导致校准器出错，使用估算公式来先顶着
        else{pinMv = (uint32_t)raw * 3300 / 4095;} 
        if (pinMv == 0) continue; // ADC2 与 WiFi 冲突时读 0，丢弃该样本

        mvSum += pinMv;  // 总电压
        valid++; // 有效数量加1
    }
    if (valid == 0) {  // 循环结束发现有效的一个没有就解锁并返回默认
        xSemaphoreGive(s_lock);
        return s_lastVoltageMv;
    }
    // 正常情况下的电压（更新到全局）：
    s_lastVoltageMv = (uint32_t)((mvSum / valid) * s_cfg.divider_ratio); // 采样电压平均值 * 分压比 = 最终电压值
    xSemaphoreGive(s_lock);  // 解锁
    return s_lastVoltageMv;
}

// 电量转换为显示的百分比
uint8_t batteryAdcReadPercent()
{
    uint32_t mv = batteryAdcReadVoltageMv();  // 读取计算转化的电压
    if (mv == 0) return 0;  // 无效值
    if (mv >= s_cfg.full_mv) return 100;  // 测出的大于满电按照满电显示
    if (mv <= s_cfg.empty_mv) return 0;  // 小于0直接无效（没电了）
    return (uint8_t)((mv - s_cfg.empty_mv) * 100 / (s_cfg.full_mv - s_cfg.empty_mv));
}

// 判断是否充电状态（粗略的猜测，不是真检测，真检测需要专门硬件）
/*
≥ 4100mV（接近满电 4200）	可能插着充电器、充到快满了
< 4100mV	可能没充（或充到一半）
*/
bool batteryAdcIsCharging()
{
    // 启发式：先刷新读数；电压接近满电则可能在充电（简化实现）
    return batteryAdcReadVoltageMv() >= 4100;
}