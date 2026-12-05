#include "battery_adc.h"        // 电池电压采样
#include "buzzer.h"             // 无源蜂鸣器驱动 + 音效队列
#include "button.h"             // 四按键扫描/去抖/长按检测，回调上报事件
#include "config_store.h"       // NVS 配置持久化（音效开关等设置项存取）
#include "frame_buffer.h"       // 	推流帧队列（入队/帧率控制/延迟与丢帧统计）
#include "lcd_driver.h"         // 1602 LCD 驱动（4-bit 直写 + 差分渲染）
#include "logger.h"             // 	日志
#include "memory_utils.h"       // 内存管理辅助类（安全分配 + SafeBuffer RAII）
#include "menu.h"               // 菜单机械层（导航/界面栈/菜单树注册）
#include "power_policy.h"       // 三档功耗状态机（CPU/WiFi/TCP 联动调度）
#include "protocol.h"           // 	0xAA55 帧解析（文本/自定义字符），渲染走回调
#include "rgb_led.h"            // SK6812 RGB 灯驱动（RMT 时序）
#include "sleep_manager.h"      // 深睡流程（退出任务→钩子清理→唤醒源）
#include "tcp_stream.h"         // TCP 推流服务（粘包重组/心跳/TONE/按键上报）
#include "time_sync.h"          // NTP 对时 + RTC 时间跨深睡恢复
#include "ui/hold_progress.h"   // 长按进度条绘制（深睡确认那个条）
#include "wifi_link.h"          //  WiFi 连接管理 + 串口配网 CLI（凭据存 NVS）

#include "apps.h"

#include <atomic>

namespace {

// 长按 overlay（按键任务写入，推流泵读取）：显示进度条期间暂停推流渲染
std::atomic<bool> s_overlayActive{false};

// 渲染回调解耦：protocol → lcd_driver，由组装根接线
uint8_t renderFrameToLcd(const DisplayFrame& f)
{
    return lcdRenderDiff(f.ddram, f.cgram, f.cgramUsed);
}

// TONE 帧回调解耦：tcp_stream → buzzer
void playToneFromStream(uint16_t freqHz, uint16_t durMs, uint8_t volume)
{
    buzzerPlayTone(freqHz, durMs, volume);
}

void onButtonPress(ButtonId id)
{
    tcpStreamSendKeyEvent(TcpKeyEvent::Press, buttonLabel(id));
}

void onButtonRelease(ButtonId id)
{
    tcpStreamSendKeyEvent(TcpKeyEvent::Release, buttonLabel(id));
}

void onButtonShortPress(ButtonId id)
{
    LOG_BUTTON_INFO("short press: %s", buttonLabel(id));
    if (id == BTN_SIDE) {
        menuHandleBackAction();  // 侧键短按 = 返回
    }
    buzzerPlayClick();
}

// 侧键长按 = 深睡流程（overlay + 进度 + 睡眠）
void onButtonLongPress(ButtonId id)
{
    if (id != BTN_SIDE) return;
    s_overlayActive.store(true);
    lcdPushOverlayFrame();
    renderHoldProgressBar("Sleep", 0);
}

void onButtonLongPressProgress(ButtonId id, uint8_t percent)
{
    if (id != BTN_SIDE) return;
    renderHoldProgressBar("Sleep", percent);
}

void onButtonLongPressComplete(ButtonId id)
{
    if (id != BTN_SIDE) return;
    LOG_BUTTON_INFO("long press complete -> deep sleep");
    enterDeepSleep();  // 睡眠提示音由 enterDeepSleep 内部播放（含等待），此处勿重复
}

void onButtonLongPressCancel(ButtonId id)
{
    if (id != BTN_SIDE) return;
    s_overlayActive.store(false);
    lcdPopOverlayFrame();
}

// 推流泵：单任务完成 accept/receive/播放（frame_buffer 假设单任务消费）
// 功耗档位与 TCP 服务起停由 powerPolicyTick 管理
void streamPumpTask(void*)
{
    while (!sleepManagerExitRequested()) {
        powerPolicyTick();

        if (wifiLinkIsConnected()) {
            ensureTimeSyncTaskRunning();
        }

        protocolSetEnabled(!menuIsInMenuMode() && !s_overlayActive.load());

        tcpStreamAccept();
        tcpStreamReceive();
        tryDisplayCachedFrames();

        // 至少延 1 个 tick：低节拍率下 pdMS_TO_TICKS(5) 会舍成 0 变成忙循环，
        // 独占 CPU 饿死 IDLE 任务触发 task_wdt（实测踩过）
        TickType_t ticks = pdMS_TO_TICKS(powerPolicyAcceptIntervalMs() > 120 ? 20 : 5);
        if (ticks < 1) ticks = 1;
        vTaskDelay(ticks);
    }
    vTaskDelete(nullptr);
}

} // namespace

extern "C" void app_main(void)
{
    loggerInit(LOG_LEVEL_INFO);
    LOG_SYSTEM_INFO("=== ESP32-S3 1602 Dachuang (ESP-IDF) ===");

    initSleepManager();
    if (isWakeupFromDeepSleep()) {
        LOG_SYSTEM_INFO("Woke from deep sleep");
        initTime(true);
    } else {
        initTime(false);
        LOG_SYSTEM_INFO("Normal boot");
    }

    // 引脚定义在 rgb_led.h：产品板 8，DevKitC-1 板载灯 48
    rgbLedInit();
    rgbLedSetColor(RgbColors::Blue);
    rgbLedSetBrightness(128);

    batteryAdcInit();

    buzzerInit();
    buzzerPlayStartup();

    lcdInit();
    lcdClear();
    lcdText("ESP-IDF 6.1 Boot", 1);
    lcdText("menu/apps OK", 2);

    ButtonCallbacks cb = {};
    cb.onPress = onButtonPress;
    cb.onRelease = onButtonRelease;
    cb.onShortPress = onButtonShortPress;
    cb.onLongPress = onButtonLongPress;
    cb.onLongPressProgress = onButtonLongPressProgress;
    cb.onLongPressComplete = onButtonLongPressComplete;
    cb.onLongPressCancel = onButtonLongPressCancel;
    buttonSetCallbacks(cb);
    initButtonsPin();
    startButtonTask();

    if (!configStoreInit()) {
        LOG_SYSTEM_ERROR("NVS init failed");
    }
    bool soundEnabled = true;
    if (configStoreLoadSoundEffects(soundEnabled)) {
        buzzerSetUiSoundEnabled(soundEnabled);
    }

    protocolSetFrameSink(renderFrameToLcd);
    protocolSetEnabled(true);

    tcpStreamSetToneHandler(playToneFromStream);
    tcpStreamInit();

    // WiFi credentials configured via serial CLI: wifi set <SSID> <PASSWORD>

    wifiLinkInit();
    wifiLinkStartCli();

    powerPolicyInit();

    // 深睡前清理钩子：先停 TCP 再停 WiFi
    sleepManagerAddPreSleepHook(tcpStreamStop);
    sleepManagerAddPreSleepHook(wifiLinkStop);

    appsRegisterMenus();
    initMenu();

    xTaskCreatePinnedToCore(streamPumpTask, "stream_pump", 4096, nullptr, 5, nullptr, 1);

    LOG_MEMORY_INFO();
    LOG_SYSTEM_INFO("boot OK (menu + apps + ui + power policy)");
}
