#include "battery_adc.h"        // 电池电压采样
#include "buzzer.h"             // 无源蜂鸣器驱动 + 音效队列
#include "button.h"             // 四按键扫描/去抖/长按检测，回调上报事件
#include "config_store.h"       // NVS 配置持久化（音效开关等设置项存取）
#include "frame_buffer.h"       // 	推流帧队列（入队/帧率控制/延迟与丢帧统计）
#include "lcd_driver.h"         // 1602 LCD 驱动（4-bit 直写 + 差分渲染）
#include "logger.h"             // 	日志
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
static std::atomic<bool> s_overlayActive{false};

// 渲染回调解耦：protocol → lcd_driver，由组装根接线
// 之后 protocol 解析完一帧就自动调用这个函数
uint8_t renderFrameToLcd(const DisplayFrame& f)
{
    // 把结构体的三个字段拆开，传给 lcd_driver 的差分渲染函数
    return lcdRenderDiff(f.ddram, f.cgram, f.cgramUsed);
}

// TONE 帧回调解耦：tcp_stream → buzzer
void playToneFromStream(uint16_t freqHz, uint16_t durMs, uint8_t volume)
{
    buzzerPlayTone(freqHz, durMs, volume);
}

// 按下按键事件上报给远程端（事件通过 TCP 发给连着的客户端）
void onButtonPress(ButtonId id)
{
    tcpStreamSendKeyEvent(TcpKeyEvent::Press, buttonLabel(id));
}

// 松开按键事件上报给远程端
void onButtonRelease(ButtonId id)
{
    tcpStreamSendKeyEvent(TcpKeyEvent::Release, buttonLabel(id));
}

// 短按按键事件上报给远程端
void onButtonShortPress(ButtonId id)
{
    LOG_BUTTON_INFO("short press: %s", buttonLabel(id));
    if (id == BTN_SIDE) {menuHandleBackAction();} // 侧键短按 = 返回
    buzzerPlayClick();
}

// 侧键长按 = 深睡流程
void onButtonLongPress(ButtonId id)
{
    if (id != BTN_SIDE) return;
    s_overlayActive.store(true);  // 设置覆盖层激活标志
    lcdPushOverlayFrame();        // 压栈
    renderHoldProgressBar("Sleep", 0);
}

// 长按进度条更新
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
    s_overlayActive.store(false);  // 长按取消了，说明覆盖层要停止
    lcdPopOverlayFrame();  // 弹栈，恢复上一次的渲染
}

// 推流泵：单任务完成 accept/receive/播放（frame_buffer 假设单任务消费）
// 功耗档位与 TCP 服务起停由 powerPolicyTick 管理
void streamPumpTask(void*)
{
    // 没有深睡请求
    while (!sleepManagerExitRequested()) {
        powerPolicyTick();  // 每帧评估功耗档位

        // WiFi 连上了就确保 NTP 对时任务在跑
        if (wifiLinkIsConnected()) {ensureTimeSyncTaskRunning();}
        // 控制协议解析开不开：在推流界面 且 没有覆盖层时
        protocolSetEnabled(!menuIsInMenuMode() && !s_overlayActive.load());

        tcpStreamAccept();   // 接受新连接
        tcpStreamReceive();  // 接收数据
        tryDisplayCachedFrames();  // 尝试显示缓存的帧

        // 至少延 1 个 tick：低节拍率下 pdMS_TO_TICKS(5) 会舍成 0 变成忙循环，独占 CPU 饿死 IDLE 任务触发 task_wdt
        TickType_t ticks = pdMS_TO_TICKS(powerPolicyAcceptIntervalMs() > 120 ? 20 : 5);
        if (ticks < 1) ticks = 1;
        vTaskDelay(ticks);   // 让出 CPU
    }
    vTaskDelete(nullptr);  // 任务退出，删除自己
}

} // namespace

extern "C" void app_main(void)
{
    Logger::init(LOG_LEVEL_INFO);  // 初始化日志系统
    LOG_SYSTEM_INFO("=== ESP32-S3 1602 Dachuang (ESP-IDF) ==="); // 开机横幅

    initSleepManager();  // 初始化深睡管理器
    if (isWakeupFromDeepSleep()) {  // 如果是深睡唤醒
        LOG_SYSTEM_INFO("Woke from deep sleep");
        initTime(true);  // 恢复时间
    }
    else {  // 正常上电
        initTime(false);  // 初始化时间
        LOG_SYSTEM_INFO("Normal boot");
    }


    rgbLedInit();  // 初始化RGB LED
    rgbLedSetColor(RgbColors::Blue);  // 设置颜色为蓝色
    rgbLedSetBrightness(128);  // 设置亮度为 128

    batteryAdcInit();  // 初始化电池ADC

    buzzerInit();  // 初始化蜂鸣器
    buzzerPlayStartup();  // 播放开机提示音

    lcdInit();  // 初始化LCD
    lcdClear(); // 清除LCD显示
    lcdText("ESP-IDF 6.1 Boot", 1);
    lcdText("T6 menu/apps OK", 2);
    lcdReconfigPwmForLightSleep();  // 切换 LEDC PWM 时钟到 RC_FAST（light sleep 兼容）

    // 初始化按键回调函数
    ButtonCallbacks cb = {};  // 创建回调结构体
    cb.onPress = onButtonPress;
    cb.onRelease = onButtonRelease;
    cb.onShortPress = onButtonShortPress;
    cb.onLongPress = onButtonLongPress;
    cb.onLongPressProgress = onButtonLongPressProgress;
    cb.onLongPressComplete = onButtonLongPressComplete;
    cb.onLongPressCancel = onButtonLongPressCancel;
    buttonSetCallbacks(cb);  // 设置按键回调函数
    initButtonsPin();  // 初始化按键引脚
    startButtonTask();  // 启动按键任务

    // 初始化配置存储
    if (!configStoreInit()) {LOG_SYSTEM_ERROR("NVS init failed");}
    bool soundEnabled = true;  // 默认开启音效
    // 从 NVS 读音效开关，读到了就应用
    if (configStoreLoadSoundEffects(soundEnabled)) {buzzerSetUiSoundEnabled(soundEnabled);}

    // protocol 解析出帧后调 renderFrameToLcd 画屏
    protocolSetFrameSink(renderFrameToLcd);
    protocolSetEnabled(true);  // 开启协议解析

    // tcp_stream 收到 TONE 帧后调 playToneFromStream 响铃
    tcpStreamSetToneHandler(playToneFromStream); // 注册回调
    tcpStreamInit();  // 初始化 TCP 流

    // ===== 开发期临时默认 WiFi（出货/开源前删除本段） =====
    // NVS 无凭据时用内置默认值，开机自动连；之后仍可串口 wifi set 覆盖
    {
        WifiCredentials existing;
        if (!wifiLinkLoadCredentials(existing)) {
            wifiLinkSaveCredentials("REDMI Turbo 4", "18128260809");
            LOG_SYSTEM_INFO("Using built-in dev WiFi credentials");
        }
    }
    // ===== 开发期临时默认 WiFi 结束 =====

    wifiLinkInit();  // 初始化 WiFi 链接
    wifiLinkStartCli();  // 启动 WiFi 客户端

    powerPolicyInit();  // 初始化功耗策略

    // 深睡前清理钩子：先停 TCP 再停 WiFi
    sleepManagerAddPreSleepHook(tcpStreamStop);
    sleepManagerAddPreSleepHook(wifiLinkStop);

    // 菜单 + 启动推流泵
    appsRegisterMenus();
    initMenu();

    xTaskCreatePinnedToCore(streamPumpTask, "stream_pump", 4096, nullptr, 5, nullptr, 1);

    LOG_MEMORY_INFO();
    LOG_SYSTEM_INFO("T6 boot OK (menu + apps + ui + power policy)");
}
