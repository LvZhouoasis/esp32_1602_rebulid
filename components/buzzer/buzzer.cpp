#include "buzzer.h"

#include <atomic>
#include <cstdint>

#include "driver/ledc.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "logger.h"

namespace {

// ==============================
// 内部常量
// ==============================

constexpr int kQueueSize = 5;                    ///< 音频队列大小
constexpr int64_t kTimeoutUs = 3000 * 1000LL;    ///< 音频请求超时时间
constexpr int kTaskStackSize = 8192;
constexpr UBaseType_t kTaskPriority = 1;

// ==============================
// 内部类型
// ==============================

enum class SoundType {
    TONE,           ///< 单音调
    BEEP,           ///< 简单提示音
    DOUBLE_BEEP,    ///< 双音提示
    SUCCESS,        ///< 成功提示音
    ERROR,          ///< 错误提示音
    WARNING,        ///< 警告音
    STARTUP,        ///< 开机音
    CLICK,          ///< 按键音
    BUSY,           ///< 忙提示音
    BACK,           ///< 返回音
    MELODY          ///< 旋律
};

struct QueueItem {
    SoundType type;
    uint16_t frequency;        ///< 频率（用于 TONE 类型）
    uint32_t durationMs;       ///< 持续时间（毫秒）
    uint8_t volume;
    int64_t timestampUs;       ///< 请求时间戳（微秒）
    const uint16_t* melody;    ///< 旋律数组指针（调用者保证生命周期覆盖播放期）
    const uint16_t* durations; ///< 持续时间数组指针
    uint16_t melodyLength;
};

// ==============================
// 模块状态
// ==============================

BuzzerConfig s_cfg;
std::atomic<uint8_t> s_volume{50};
std::atomic<bool> s_uiSoundEnabled{true};
std::atomic<int> s_outstanding{0};   ///< 未完成音效计数：入队即 +1，播放完（或超时丢弃）才 -1
QueueHandle_t s_queue = nullptr;
TaskHandle_t s_task = nullptr;
SemaphoreHandle_t s_lock = nullptr;  ///< LEDC 操作互斥

// ==============================
// 内部辅助函数
// ==============================

uint8_t clampVolume(uint8_t volume) {
    return volume > 100 ? 100 : volume;
}

// 音量→占空比按 10-bit 满量程映射
uint32_t volumeToDuty(uint8_t volume) {
    return static_cast<uint32_t>(clampVolume(volume)) * 1023u / 100u;
}

void lockTone() {
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
}

void unlockTone() {
    if (s_lock) xSemaphoreGive(s_lock);
}

void toneStart(uint16_t frequency, uint8_t volume) {
    lockTone();
    ledc_set_freq(LEDC_LOW_SPEED_MODE, static_cast<ledc_timer_t>(s_cfg.ledc_timer), frequency);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, static_cast<ledc_channel_t>(s_cfg.ledc_channel), volumeToDuty(volume));
    ledc_update_duty(LEDC_LOW_SPEED_MODE, static_cast<ledc_channel_t>(s_cfg.ledc_channel));
    unlockTone();
}

// 完全停止 PWM，引脚停在低电平（避免发热）
void toneStop() {
    lockTone();
    ledc_stop(LEDC_LOW_SPEED_MODE, static_cast<ledc_channel_t>(s_cfg.ledc_channel), 0);
    unlockTone();
}

void toneBlocking(uint16_t frequency, uint32_t durationMs, uint8_t volume) {
    if (frequency == 0) {
        toneStop();
        vTaskDelay(pdMS_TO_TICKS(durationMs));
        return;
    }
    toneStart(frequency, volume);
    vTaskDelay(pdMS_TO_TICKS(durationMs));
    toneStop();
}

void enqueueSimple(SoundType type) {
    QueueItem item = {};
    item.type = type;
    item.volume = s_volume.load();
    item.timestampUs = esp_timer_get_time();

    if (!s_queue) return;
    // 入队即占用：堵住"已入队还没出队"窗口内 busy==false 导致深睡误判的竞态
    s_outstanding.fetch_add(1);
    if (xQueueSend(s_queue, &item, 0) != pdTRUE) {
        s_outstanding.fetch_sub(1);  // 队列满，回退计数
    }
}

bool enqueueSound(const QueueItem& item) {
    if (!s_queue) return false;
    if (esp_timer_get_time() - item.timestampUs > kTimeoutUs) return false;  // 超时，忽略请求

    s_outstanding.fetch_add(1);
    if (xQueueSend(s_queue, &item, 0) != pdTRUE) {
        s_outstanding.fetch_sub(1);
        return false;
    }
    return true;
}

void playSimpleSound(const QueueItem& item) {
    switch (item.type) {
        case SoundType::TONE:
            toneBlocking(item.frequency, item.durationMs, item.volume);
            break;

        case SoundType::BEEP:
            toneBlocking(2000, 100, item.volume);
            break;

        case SoundType::DOUBLE_BEEP:
            toneBlocking(2000, 80, item.volume);
            vTaskDelay(pdMS_TO_TICKS(80));
            toneBlocking(2000, 80, item.volume);
            break;

        case SoundType::SUCCESS:
            toneBlocking(NOTE_C5, 100, item.volume);
            vTaskDelay(pdMS_TO_TICKS(50));
            toneBlocking(NOTE_E5, 100, item.volume);
            vTaskDelay(pdMS_TO_TICKS(50));
            toneBlocking(NOTE_G5, 200, item.volume);
            break;

        case SoundType::ERROR:
            toneBlocking(NOTE_A4, 150, item.volume);
            vTaskDelay(pdMS_TO_TICKS(50));
            toneBlocking(NOTE_F4, 150, item.volume);
            vTaskDelay(pdMS_TO_TICKS(50));
            toneBlocking(NOTE_D4, 300, item.volume);
            break;

        case SoundType::WARNING:
            for (int i = 0; i < 3; i++) {
                toneBlocking(1000, 100, item.volume);
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            break;

        case SoundType::STARTUP:
            toneBlocking(NOTE_E5, 100, item.volume);
            vTaskDelay(pdMS_TO_TICKS(50));
            toneBlocking(NOTE_C5, 100, item.volume);
            break;

        case SoundType::CLICK:
            toneBlocking(3000, 30, item.volume);
            break;

        case SoundType::BACK:
            toneBlocking(NOTE_A4, 28, item.volume);
            break;

        case SoundType::BUSY:
            toneBlocking(1500, 50, item.volume);
            vTaskDelay(pdMS_TO_TICKS(30));
            toneBlocking(1500, 50, item.volume);
            vTaskDelay(pdMS_TO_TICKS(30));
            toneBlocking(1500, 50, item.volume);
            break;

        case SoundType::MELODY:
            break;  // 由 playMelodyItem 处理
    }
}

void playMelodyItem(const QueueItem& item) {
    if (item.melody && item.durations) {
        int64_t startTime = esp_timer_get_time();
        int64_t accumulatedDurationUs = 0;

        for (uint16_t i = 0; i < item.melodyLength; i++) {
            // 有新的短音效排队时打断当前旋律
            if (uxQueueMessagesWaiting(s_queue) > 0) {
                QueueItem nextItem;
                if (xQueuePeek(s_queue, &nextItem, 0) == pdTRUE) {
                    if (nextItem.type != SoundType::MELODY) {
                        break;
                    }
                }
            }

            uint16_t freq = item.melody[i];
            uint16_t durMs = item.durations[i];

            accumulatedDurationUs += static_cast<int64_t>(durMs) * 1000;
            int64_t targetEndTime = startTime + accumulatedDurationUs;
            int64_t remainingUs = targetEndTime - esp_timer_get_time();

            if (remainingUs > 0) {
                if (freq == 0) {
                    toneStop();
                } else {
                    toneStart(freq, item.volume);
                }
                // 长音让出 CPU，短音忙等补齐，保证旋律节拍不漂移
                if (remainingUs > 20000) {
                    vTaskDelay(pdMS_TO_TICKS(static_cast<uint32_t>(remainingUs / 1000)));
                    esp_rom_delay_us(static_cast<uint32_t>(remainingUs % 1000));
                } else {
                    esp_rom_delay_us(static_cast<uint32_t>(remainingUs));
                }
            } else if (freq > 0) {
                // 已落后于节拍：跳过等待，但极短发声避免完全吞音
                toneStart(freq, item.volume);
                esp_rom_delay_us(1000);
            }
        }
        toneStop();  // 旋律结束关闭蜂鸣器
    }
}

void processQueueItem(const QueueItem& item) {
    // 再次检查超时，过期请求直接丢弃
    if (esp_timer_get_time() - item.timestampUs > kTimeoutUs) return;

    if (item.type == SoundType::MELODY) {
        playMelodyItem(item);
    } else {
        playSimpleSound(item);
    }
}

void buzzerTaskFunction(void* parameter) {
    QueueItem item;

    for (;;) {
        if (xQueueReceive(s_queue, &item, portMAX_DELAY) == pdTRUE) {
            processQueueItem(item);
            // 播放完成（或超时跳过）才清 busy；多音效排队期间保持 busy
            s_outstanding.fetch_sub(1);
        }
    }
}

} // namespace

// ==============================
// 公共 API 函数实现
// ==============================

void buzzerInit(const BuzzerConfig& cfg) {
    if (s_queue != nullptr) return;

    s_cfg = cfg;
    s_volume.store(clampVolume(cfg.default_volume));

    if (s_lock == nullptr) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (s_lock == nullptr) {
        LOG_SYSTEM_ERROR("Buzzer mutex create failed");
        return;
    }

    ledc_timer_config_t timerCfg = {};
    timerCfg.speed_mode = LEDC_LOW_SPEED_MODE;
    timerCfg.duty_resolution = LEDC_TIMER_10_BIT;
    timerCfg.timer_num = static_cast<ledc_timer_t>(cfg.ledc_timer);
    timerCfg.freq_hz = cfg.pwm_freq;
    timerCfg.clk_cfg = LEDC_AUTO_CLK;
    if (ledc_timer_config(&timerCfg) != ESP_OK) {
        LOG_SYSTEM_ERROR("Buzzer ledc_timer_config failed");
        return;
    }

    // duty=0 即引脚常低，防止浮空毛刺，也无初始化杂音
    ledc_channel_config_t chanCfg = {};
    chanCfg.gpio_num = cfg.gpio_num;
    chanCfg.speed_mode = LEDC_LOW_SPEED_MODE;
    chanCfg.channel = static_cast<ledc_channel_t>(cfg.ledc_channel);
    chanCfg.timer_sel = static_cast<ledc_timer_t>(cfg.ledc_timer);
    chanCfg.duty = 0;
    chanCfg.hpoint = 0;
    if (ledc_channel_config(&chanCfg) != ESP_OK) {
        LOG_SYSTEM_ERROR("Buzzer ledc_channel_config failed");
        return;
    }

    s_queue = xQueueCreate(kQueueSize, sizeof(QueueItem));
    if (s_queue == nullptr) {
        LOG_SYSTEM_ERROR("Buzzer queue create failed");
        return;
    }

    if (xTaskCreate(
            buzzerTaskFunction,
            "BuzzerTask",
            kTaskStackSize,
            nullptr,
            kTaskPriority,
            &s_task) != pdPASS) {
        // 任务创建失败必须回滚队列：否则入队只增 busy 计数、无人消费，buzzerIsBusy 恒真
        s_task = nullptr;
        vQueueDelete(s_queue);
        s_queue = nullptr;
        LOG_SYSTEM_ERROR("Buzzer task create failed");
        return;
    }

    LOG_SYSTEM_INFO("Buzzer initialized on GPIO%d (LEDC channel %d, timer %d)",
                    cfg.gpio_num, cfg.ledc_channel, cfg.ledc_timer);
}

void buzzerTone(uint16_t frequency, uint8_t volume) {
    if (frequency == 0) {
        buzzerNoTone();
        return;
    }
    toneStart(frequency, volume);
}

void buzzerNoTone() {
    toneStop();
}

bool buzzerIsBusy() {
    return s_outstanding.load() > 0;
}

void buzzerSetUiSoundEnabled(bool enabled) {
    s_uiSoundEnabled.store(enabled);
    LOG_SYSTEM_INFO("UI sound effects %s", enabled ? "enabled" : "disabled");
}

bool buzzerIsUiSoundEnabled() {
    return s_uiSoundEnabled.load();
}

// 【恢复】设置默认音量：快捷音效（buzzerBeep/buzzerPlay*）入队时取该值作为播放音量
void buzzerSetVolume(uint8_t volume) {
    s_volume.store(clampVolume(volume));
}

// 【恢复】获取当前默认音量
uint8_t buzzerGetVolume() {
    return s_volume.load();
}

// ==============================
// 快捷音效函数实现
// ==============================

void buzzerBeep() {
    enqueueSimple(SoundType::BEEP);
}

void buzzerPlayError() {
    enqueueSimple(SoundType::ERROR);
}

void buzzerPlayWarning() {
    enqueueSimple(SoundType::WARNING);
}

void buzzerPlayStartup() {
    enqueueSimple(SoundType::STARTUP);
}

void buzzerPlayClick() {
    enqueueSimple(SoundType::CLICK);
}

void buzzerPlayTone(uint16_t frequency, uint16_t duration, uint8_t volume) {
    QueueItem item = {};
    item.type = SoundType::TONE;
    item.frequency = frequency;
    item.durationMs = duration;
    item.volume = clampVolume(volume);
    item.timestampUs = esp_timer_get_time();
    enqueueSound(item);
}

void buzzerPlayNavigateSound() {
    if (!s_uiSoundEnabled.load()) return;
    buzzerPlayClick();
}

void buzzerPlaySelectSound() {
    if (!s_uiSoundEnabled.load()) return;
    buzzerBeep();
}

void buzzerPlayBackSound() {
    if (!s_uiSoundEnabled.load()) return;
    enqueueSimple(SoundType::BACK);
}

void buzzerPlaySleepSound() {
    if (!s_uiSoundEnabled.load()) return;
    buzzerPlayWarning();
}

// ==============================
// 【恢复】扩展快捷音效函数实现
// ==============================

// 【恢复】双音提示（非阻塞入队）：两声 2000Hz 短"嘀嘀"，用于二次确认/双击反馈
void buzzerDoubleBeep() {
    enqueueSimple(SoundType::DOUBLE_BEEP);
}

// 【恢复】成功提示音（非阻塞入队）：C5→E5→G5 上行三音，用于操作成功反馈
void buzzerPlaySuccess() {
    enqueueSimple(SoundType::SUCCESS);
}

// 【恢复】忙提示音（非阻塞入队）：1500Hz 三连短音，提示系统忙/请稍候
void buzzerPlayBusy() {
    enqueueSimple(SoundType::BUSY);
}

// 【恢复】自定义旋律播放（非阻塞入队）：按频率数组+时长数组依次播放，
// 旋律数据指针的生命周期须覆盖播放期（由调用者保证，通常为静态数组）。
// 频率 0 表示休止符（NOTE_REST）。
void buzzerPlayMelody(const uint16_t* notes, const uint16_t* durations, size_t length, uint8_t volume) {
    QueueItem item = {};
    item.type = SoundType::MELODY;
    item.volume = clampVolume(volume);
    item.timestampUs = esp_timer_get_time();
    item.melody = notes;
    item.durations = durations;
    item.melodyLength = static_cast<uint16_t>(length);
    enqueueSound(item);
}
