#include "buzzer.h"

#include <atomic>
#include <cstdint>

#include "driver/ledc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "logger.h"

namespace {

constexpr int kQueueSize = 5;  // 音效队列深度，最多积压 5 个待播音效，满了新音效丢弃
constexpr int64_t kTimeoutUs = 3000 * 1000LL; // 音频请求超时时间，3秒（万一某个音效卡住（比如频率异常），3 秒后强制停，防止永久响）
constexpr int kTaskStackSize = 8192; // 播放任务的栈大小
constexpr UBaseType_t kTaskPriority = 1; // 播放任务优先级（ button 任务同级，低优先级——声音不急）

// 内部类型
enum class SoundType {
    TONE,           // 单音调
    BEEP,           // 简单提示音
    ERROR,          // 错误提示音
    WARNING,        // 警告音
    STARTUP,        // 开机音
    CLICK,          // 按键音
    BACK            // 返回音
};

// 一次播放请求的完整数据包（音效队列的"一格"中放的东西）
struct QueueItem {
    SoundType type;            // 声音类型（上面的枚举类型）
    uint16_t frequency;        // 频率（TONE 类型专用，响什么音调）
    uint32_t durationMs;       // 持续时间（毫秒）响多久
    uint8_t volume;            // 音量 0~100
    int64_t timestampUs;       // 入队时刻（微秒），用于判断超时
};

// 全局变量，模块
BuzzerConfig s_cfg;  // 存放配置的全局变量（存引脚/音量/定时器号）
std::atomic<uint8_t> s_volume{50};  // 当前音量
std::atomic<bool> s_uiSoundEnabled{true};  // 音效开关
std::atomic<int> s_outstanding{0};  // 未完成音效计数：入队即 +1，播放完（或超时丢弃）才 -1（buzzerIsBusy() 就是查它 > 0（队列空了但还在播 = 忙））
QueueHandle_t s_queue = nullptr;  // 存放音效队列的全局变量
TaskHandle_t s_task = nullptr;    // 播放任务句柄
SemaphoreHandle_t s_lock = nullptr;  // LEDC 操作互斥锁

// 内部辅助函数
// 音量钳位保护——传进来超过 100 就按 100 算，防止越界
uint8_t clampVolume(uint8_t volume) {return volume > 100 ? 100 : volume;}

// 音量→占空比按 10-bit 满量程映射（历史上 8-bit 映射导致音量只剩 1/4，勿回归）
// 1023是10bit，10位分辨率
// 255（8位分辨率） 只有 1023 的 1/4，也就是"满音量"实际只有 25% 音量
uint32_t volumeToDuty(uint8_t volume) {return static_cast<uint32_t>(clampVolume(volume)) * 1023u / 100u;}  // volume × 1023 ÷ 100

// 拿锁
void lockTone() {if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);}

// 还锁
void unlockTone() {if (s_lock) xSemaphoreGive(s_lock);}

// 
void toneStart(uint16_t frequency, uint8_t volume)
{
    lockTone();
    // 改 PWM 频率（对于蜂鸣器来说就是换音调（2000Hz=高音，500Hz=低音））
    ledc_set_freq(LEDC_LOW_SPEED_MODE, static_cast<ledc_timer_t>(s_cfg.ledc_timer), frequency);  // ledc_set_freq(模式, 定时器, 频率)
    // 改占空比（改 PWM 的占空比（高电平时间占比）） = 调音量
    ledc_set_duty(LEDC_LOW_SPEED_MODE, static_cast<ledc_channel_t>(s_cfg.ledc_channel), volumeToDuty(volume));  // ledc_set_duty(模式, 通道, 占空比)
    ledc_update_duty(LEDC_LOW_SPEED_MODE, static_cast<ledc_channel_t>(s_cfg.ledc_channel)); // 设置生效（更新）
    unlockTone();
}

// 完全停止 PWM，引脚停在低电平（避免发热）
void toneStop()
{
    lockTone();
    ledc_stop(LEDC_LOW_SPEED_MODE, static_cast<ledc_channel_t>(s_cfg.ledc_channel), 0);  // 停止指定通道的 PWM 输出，并把引脚锁在固定电平
    unlockTone();
}

// 响一个音、卡住等它响完再继续——"阻塞版"的发声函数
void toneBlocking(uint16_t frequency, uint32_t durationMs, uint8_t volume)
{
    if (frequency == 0) {
        // 频率 0 = 休止符（静音 N 毫秒）——旋律里的"停顿"就是靠它
        toneStop();
        vTaskDelay(pdMS_TO_TICKS(durationMs));  // 阻塞一段时间
        return;
    }
    toneStart(frequency, volume);  // 响
    vTaskDelay(pdMS_TO_TICKS(durationMs)); // 响一段时间，也是阻塞
    toneStop(); // 响完一段阻塞的时间就停下
}

// 把一个简单音效（如 CLICK/BEEP）打包塞进队列
void enqueueSimple(SoundType type)
{
    QueueItem item = {};
    item.type = type;   // 声音类型
    item.volume = s_volume.load();  // 默认等于当前全局音量（用load是对原子变量的操读取操作）
    item.timestampUs = esp_timer_get_time();  // 时间戳，放过期用

    if (!s_queue) return;
    // 入队即占用：堵住"已入队还没出队"窗口内 busy==false 导致深睡误判的竞态
    /*
    入队成功的瞬间（还没出队）:
    队列非空 → 但播放任务还没取走
    如果不提前 +1 → buzzerIsBusy() 返回 false（以为闲着）→ 深睡流程判断"没声音在放" → 强行关机 → 声音被掐断！
    */
    s_outstanding.fetch_add(1); // 先加1（原子+1）多任务同时加不会算错
    if (xQueueSend(s_queue, &item, 0) != pdTRUE) {
        s_outstanding.fetch_sub(1);  // 队列满，回退计数（原子-1）
    }
}

// 通用版的入队函数，能发任何类型的音效请求（含 TONE） 
bool enqueueSound(const QueueItem& item) {
    if (!s_queue) return false;
    /*调用者可能在系统繁忙时排了一堆音效，播放任务跟不上——等到真正播出时可能已经过了几秒，再响就是"迟到的提示音"，反而干扰用户。过期直接丢，宁可不响也不响过时的。 */
    if (esp_timer_get_time() - item.timestampUs > kTimeoutUs) return false;  // 超时，忽略请求

    s_outstanding.fetch_add(1);  // 原子+1
    if (xQueueSend(s_queue, &item, 0) != pdTRUE) {
        s_outstanding.fetch_sub(1);
        return false;
    }
    return true;
}

// 声音状态分发器（播放任务循环调用）
void processQueueItem(const QueueItem& item)
{
    // 再次检查超时，过期请求直接丢弃
    if (esp_timer_get_time() - item.timestampUs > kTimeoutUs) return;
    // 状态分发
    switch (item.type) {
        // 一声指定频率的音，响完为止
        case SoundType::TONE:
            toneBlocking(item.frequency, item.durationMs, item.volume);
            break;
        // 固定剧本：2000Hz 响 100ms
        case SoundType::BEEP:
            toneBlocking(2000, 100, item.volume);
            break;
        // ERROR 分支（降调三连）
        case SoundType::ERROR:
            toneBlocking(NOTE_A4, 150, item.volume);
            vTaskDelay(pdMS_TO_TICKS(50));
            toneBlocking(NOTE_F4, 150, item.volume);
            vTaskDelay(pdMS_TO_TICKS(50));
            toneBlocking(NOTE_D4, 300, item.volume);
            break;
        // WARNING 分支（三声1000Hz 100ms）
        case SoundType::WARNING:
            for (int i = 0; i < 3; i++) {
                toneBlocking(1000, 100, item.volume);
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            break;
        // E5(100ms) → 停50ms → C5(100ms)	短促两声（开机）
        case SoundType::STARTUP:
            toneBlocking(NOTE_E5, 100, item.volume);
            vTaskDelay(pdMS_TO_TICKS(50));
            toneBlocking(NOTE_C5, 100, item.volume);
            break;
        // 极短"嗒"（按键按下声）
        case SoundType::CLICK:
            toneBlocking(3000, 30, item.volume);
            break;
        // 更短"嗒"（返回音效）
        case SoundType::BACK:
            toneBlocking(NOTE_A4, 28, item.volume);
            break;
    }
}

// 
void buzzerTaskFunction(void* parameter) 
{
    (void)parameter;
    QueueItem item;

    while(true) {
        // 阻塞等队列（死等）
        if (xQueueReceive(s_queue, &item, portMAX_DELAY) == pdTRUE) {
            processQueueItem(item);  // 有音效数据就取走
            // 播放完成（或超时跳过）才清 busy；多音效排队期间保持 busy
            s_outstanding.fetch_sub(1);  // 播完记账（忙→闲）
        }
    }
}

}  // namespace


// 公共API函数
void buzzerInit(const BuzzerConfig& cfg) {
    if (s_queue != nullptr) return;  // // 已经初始化过直接走

    s_cfg = cfg;   // 保存配置
    s_volume.store(clampVolume(cfg.default_volume));  // 音量钳位后存

    if (s_lock == nullptr) {s_lock = xSemaphoreCreateMutex();} // 创建锁
    if (s_lock == nullptr) {  // 创建失败直接返回
        LOG_SYSTEM_ERROR("Buzzer mutex create failed");
        return;
    }

    ledc_timer_config_t timerCfg = {};   // 初始清空结构体
    timerCfg.speed_mode = LEDC_LOW_SPEED_MODE;  // 低速模式
    timerCfg.duty_resolution = LEDC_TIMER_10_BIT;  // 设置10位分辨率
    timerCfg.timer_num = static_cast<ledc_timer_t>(cfg.ledc_timer);  // 计时器3
    timerCfg.freq_hz = cfg.pwm_freq;  // 2000Hz默认
    timerCfg.clk_cfg = LEDC_AUTO_CLK;  // 自动分配时钟
    if (ledc_timer_config(&timerCfg) != ESP_OK) {  // 配置
        LOG_SYSTEM_ERROR("Buzzer ledc_timer_config failed");
        return;
    }

    // duty=0 即引脚常低：防止浮空毛刺，也无初始化杂音
    ledc_channel_config_t chanCfg = {};   // 初始清空结构体
    chanCfg.gpio_num = cfg.gpio_num;  // GPIO13
    chanCfg.speed_mode = LEDC_LOW_SPEED_MODE;  // 低速模式
    chanCfg.channel = static_cast<ledc_channel_t>(cfg.ledc_channel);  // 通道
    chanCfg.timer_sel = static_cast<ledc_timer_t>(cfg.ledc_timer); // 计时器
    chanCfg.duty = 0;  // 防止毛刺，开机不会滋一声
    chanCfg.hpoint = 0;
    if (ledc_channel_config(&chanCfg) != ESP_OK) {  // 配置通道
        LOG_SYSTEM_ERROR("Buzzer ledc_channel_config failed");
        return;
    }

    s_queue = xQueueCreate(kQueueSize, sizeof(QueueItem));  // 创建队列
    if (s_queue == nullptr) {
        LOG_SYSTEM_ERROR("Buzzer queue create failed");
        return;
    }
    // 启动播放任务 + 失败回滚
    if (xTaskCreate(buzzerTaskFunction, "BuzzerTask", kTaskStackSize, nullptr, kTaskPriority, &s_task) != pdPASS) {
        // 任务创建失败必须回滚队列：否则入队只增 busy 计数、无人消费，buzzerIsBusy 恒真
        s_task = nullptr;
        vQueueDelete(s_queue);  // 关键：回滚队列
        /*任务创建失败时如果不删队列——快捷函数还在往队列塞东西、s_outstanding 一直 +1，但没人消费 → buzzerIsBusy() 永远 true → 深睡流程被"永远在响"卡住。所以必须回滚干净*/
        s_queue = nullptr;
        LOG_SYSTEM_ERROR("Buzzer task create failed");
        return;
    }

    LOG_SYSTEM_INFO("Buzzer initialized on GPIO%d (LEDC channel %d, timer %d)",
                    cfg.gpio_num, cfg.ledc_channel, cfg.ledc_timer);
}

// 询问蜂鸣器忙碌状态
bool buzzerIsBusy() {return s_outstanding.load() > 0;} // 排队中 + 正在播的音效不为0说明蜂鸣器忙碌

// 蜂鸣器开关器（使不使用蜂鸣器）
void buzzerSetUiSoundEnabled(bool enabled)
{
    s_uiSoundEnabled.store(enabled);
    LOG_SYSTEM_INFO("UI sound effects %s", enabled ? "enabled" : "disabled");
}

// 获取蜂鸣器使用状态（在不在使用）
bool buzzerIsUiSoundEnabled() {return s_uiSoundEnabled.load();}


// 快捷音效函数
// 响一声
void buzzerBeep() {enqueueSimple(SoundType::BEEP);}

// 失败音效
void buzzerPlayError() {enqueueSimple(SoundType::ERROR);}

// 警告音效
void buzzerPlayWarning() {enqueueSimple(SoundType::WARNING);}

// 开机音乐
void buzzerPlayStartup() {enqueueSimple(SoundType::STARTUP);}

// 快速响一下
void buzzerPlayClick() {enqueueSimple(SoundType::CLICK);}

// 入队播放一个指定频率+时长+音量的音
void buzzerPlayTone(uint16_t frequency, uint16_t duration, uint8_t volume) {
    QueueItem item = {};  // 清空一个配置结构体
    item.type = SoundType::TONE;   // 设置普通音效类型
    item.frequency = frequency;  // 设置频率
    item.durationMs = duration;  // 设置时长
    item.volume = clampVolume(volume);  // 设置钳位后的音量
    item.timestampUs = esp_timer_get_time();  // 记录时间戳，防过期
    enqueueSound(item);  // 塞进队列
}

// 导航音效（按钮按下换菜单音效）
void buzzerPlayNavigateSound() {
    if (!s_uiSoundEnabled.load()) return;  // 蜂鸣器开关没开直接返回
    buzzerPlayClick();  // 按下按键就响一声
}

// 菜单确认/进入音效
void buzzerPlaySelectSound() {
    if (!s_uiSoundEnabled.load()) return; // 蜂鸣器开关没开直接返回
    buzzerBeep();  // 滴一声
}

// 菜单返回音效
void buzzerPlayBackSound() {
    if (!s_uiSoundEnabled.load()) return; // 蜂鸣器开关没开直接返回
    enqueueSimple(SoundType::BACK);  // 28ms 短"嗒"
}

// 深睡前提示音效
void buzzerPlaySleepSound() {
    if (!s_uiSoundEnabled.load()) return; // 蜂鸣器开关没开直接返回
    buzzerPlayWarning();  // "嘟嘟嘟"三连
}