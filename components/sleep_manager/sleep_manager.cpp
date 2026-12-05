#include "sleep_manager.h"

#include <cstdio>

#include "button.h"
#include "buzzer.h"
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lcd_driver.h"
#include "logger.h"
#include "rgb_led.h"
#include "time_sync.h"

namespace {

constexpr int kPowerButtonPin = 12;   // 电源键引脚
constexpr int kMaxPreSleepHooks = 8;  // 钩子列表上限

volatile bool s_exitRequested = false;  // 全局退出标志（所有任务查它）
void (*s_preSleepHooks[kMaxPreSleepHooks])() = {};  // 存注册进来的清理函数
int s_preSleepHookCount = 0;  // 数组里有效元素的数量

}  // namespace

// 初始化函数
void initSleepManager()
{
    s_exitRequested = false;  // 初始退出标志

    // 如果上次进入深睡时启用了 GPIO hold，唤醒后需要显式释放（RTC 外设状态恢复）
    gpio_deep_sleep_hold_dis();  // 全局释放深睡时锁住的所有 GPIO（保持住断电前的电平状态）
    gpio_hold_dis(static_cast<gpio_num_t>(kPowerButtonPin)); // 单独释放电源键的 hold（保持电源按键的检测状态，CPU可以正常读取）
    gpio_pulldown_en(static_cast<gpio_num_t>(kPowerButtonPin)); // 给电源键启用下拉电阻，变高电平就唤醒（松开时读 0，按下接 3.3V 变 1）

    LOG_SLEEP_DEBUG("Sleep manager initialized");
}

// 询任务退出标志
bool sleepManagerExitRequested() {return s_exitRequested;}

// 往"睡前任务清单"里登记一个清理函数（把函数指针放进数组里）
void sleepManagerAddPreSleepHook(void (*fn)())
{
    if (fn == nullptr) {return;}  // 传入空指针则直接返回
    if (s_preSleepHookCount >= kMaxPreSleepHooks) {
        LOG_SLEEP_WARN("PreSleep hook table full, ignoring hook");
        return;
    }
    s_preSleepHooks[s_preSleepHookCount++] = fn;  // 放清理函数进数组
}

// 执行深睡函数
void enterDeepSleep() {
    lcdText("Entering Sleep", 1);
    lcdText("", 2);

    LOG_SLEEP_INFO("Preparing to enter deep sleep...");

    // 1. 设置任务退出标志（含时间同步任务）
    LOG_SLEEP_DEBUG("Signaling tasks to exit...");
    s_exitRequested = true;
    timeSyncRequestStop();   // 停 NTP 任务

    // 2. 请求按键任务退出并等待其句柄回收（最多 500ms）。
    //本函数常在按键 Handle 任务内被调用，等待条件须排除自身句柄，否则必空等满 500ms。
    buttonRequestStop();  // 按键任务退出标志函数
    const TaskHandle_t selfHandle = xTaskGetCurrentTaskHandle(); // 拿到"当前正在跑的自己"
    int waitCount = 0;  // 等待计数器
    while (waitCount < 50) {  // 最多50次轮询各个任务状态
        const TaskHandle_t scanH = buttonScanTaskHandle();  // 按键扫描任务句柄
        const TaskHandle_t handleH = buttonHandleTaskHandle();  // 按键处理任务句柄
        // 记录状态
        const bool scanGone = (scanH == nullptr) || (scanH == selfHandle);
        const bool handleGone = (handleH == nullptr) || (handleH == selfHandle);
        if (scanGone && handleGone) {break;}  // 两个任务都退出了，跳出循环
        vTaskDelay(pdMS_TO_TICKS(10));
        waitCount++;
    }
    LOG_SLEEP_DEBUG("Tasks exit wait completed (%d ms)", waitCount * 10);

    lcdText("Sleep...", 1);
    lcdText("", 2);

    // 3. 运行 PreSleep 钩子（网络/TCP 清理由上层注册，本组件不感知 connectivity）
    for (int i = 0; i < s_preSleepHookCount; ++i) {
        // 执行每个注册的清理函数
        if (s_preSleepHooks[i] != nullptr) {s_preSleepHooks[i]();}
    }

    // 4. 保存当前时间戳和 RTC 计数器到 RTC 内存（含 RTC 域供电配置）
    timeSyncNoteSleepEntry();

    // 5. 渐暗背光（按实际亮度步进，每次 -10 / 10ms，避免空转到 255）
    for (int i = brightness; i > 0; i -= 10) {
        int next = i - 10;
        if (next < 0) {next = 0;}
        setLcdBrightness(static_cast<uint8_t>(next));
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    setLcdBrightness(0);

    // 6. 蜂鸣器睡眠提示音：入队即置 busy，预延迟 30ms 再等待播完（防止提示音被截断）
    buzzerPlaySleepSound();
    vTaskDelay(pdMS_TO_TICKS(30));
    for (int i = 0; i < 20 && buzzerIsBusy(); ++i) {vTaskDelay(pdMS_TO_TICKS(50));}

    // 7. RGB 熄灯（防止灯珠保持最后颜色直到唤醒）
    rgbLedSetColor(RgbColors::Black);

    // 8. 配置电源键为唤醒源（EXT0，高电平按下唤醒）
    gpio_hold_dis(static_cast<gpio_num_t>(kPowerButtonPin));   // 释放可能的锁定状态
    gpio_pulldown_en(static_cast<gpio_num_t>(kPowerButtonPin));  // 启用内部下拉
    vTaskDelay(pdMS_TO_TICKS(10));  // 等待下拉稳定

    int pinState = gpio_get_level(static_cast<gpio_num_t>(kPowerButtonPin));
    LOG_SLEEP_DEBUG("BUTTON_POWER_PIN state before sleep: %d", pinState);

    if (pinState == 1) {  // 按键还按着
        LOG_SLEEP_WARN("Button is pressed, waiting for release...");
        // 最多等 3 秒（卡死时不至于永久循环），超时后继续深睡
        int releaseWaitMs = 0;
        while (gpio_get_level(static_cast<gpio_num_t>(kPowerButtonPin)) == 1 && releaseWaitMs < 3000) {
            vTaskDelay(pdMS_TO_TICKS(50));  // 不松开就等
            releaseWaitMs += 50;
        }
        if (releaseWaitMs >= 3000) {
            LOG_SLEEP_WARN("Button release wait timed out after 3000ms, continuing to sleep anyway");
        }
        vTaskDelay(pdMS_TO_TICKS(100));  // 松开后去抖动
        LOG_SLEEP_DEBUG("Button released");
    }

    esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(kPowerButtonPin), 1);  // 高电平唤醒

    // 在深度睡眠期间保持 GPIO 配置
    gpio_hold_en(static_cast<gpio_num_t>(kPowerButtonPin));

    LOG_SLEEP_INFO("Entering deep sleep...");
    vTaskDelay(pdMS_TO_TICKS(100));  // 确保日志输出完成和所有任务停止

    // 刷新串口缓冲区
    fflush(stdout);

    esp_deep_sleep_start();  // 进入深度睡眠
}

// 判断是不是从深睡醒来
bool isWakeupFromDeepSleep() {
    // 唤醒路径保留 RTC 外设状态判断：EXT0 由 RTC 外设检测
    // 读唤醒原因位图（哪个唤醒源触发的）并且 只看 EXT0 位（电源键），是1代表唤醒
    return (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_EXT0)) != 0;
}
