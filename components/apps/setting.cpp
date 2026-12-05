#include "setting.h"

#include <cstdio>
#include <string>

#include "battery_adc.h"
#include "button.h"
#include "buzzer.h"
#include "config_store.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "sleep_manager.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lcd_driver.h"
#include "logger.h"
#include "menu.h"
#include "ui/hold_progress.h"
#include "wifi_link.h"

#include "apps_internal.h"

void handleBrightnessInterface();   // 亮度调节的帧处理
void handleBatteryInfoInterface();  // 电池信息的帧处理
void handleConnectInfoInterface();  // 连接信息的帧处理

namespace {

// 长按进度条开始——按住 300ms 后显示进度条
constexpr uint32_t kToggleProgressStartMs = 300; 
// 触发阈值——按住 1800ms 才真正切换音效开关
constexpr uint32_t kToggleTriggerMs = 1800; 

// 亮度调节界面状态机
struct BrightnessScreenState {
    bool active = false;       // 是否在这个界面
    int lastBrightness = -1;   // 上次亮度值（变了才刷新）
    bool exitPending = false;  // 是否有退出请求
    uint32_t exitAtMs = 0;     // 退出时刻
};

// 电池信息界面状态机
struct BatteryInfoScreenState {
    bool active = false;             // 是否在这个界面
    uint32_t lastBatteryUpdate = 0;  // 上次更新电池信息时间戳
};

// 连接信息界面状态机
struct ConnectInfoScreenState {
    bool active = false;         // 是否在这个界面
    uint32_t lastRefreshMs = 0;  // 上次刷新连接信息时间戳
};

// 以上的全局变量
BrightnessScreenState s_brightnessScreen;
BatteryInfoScreenState s_batteryInfoScreen;
ConnectInfoScreenState s_connectInfoScreen;

// 显示"长按切换"的提示页面（只是显示不用于切换操作）
void s_showTogglePrompt(const char* itemName, bool enabled)
{
    char line1[17];
    snprintf(line1, sizeof(line1), "%s:%s", itemName, enabled ? "ON" : "OFF");
    lcdText(line1, 1);
    lcdText("Long Press C", 2);
}

// "长按确认"的交互流程——显示进度条、按住 1.8 秒才触发切换
bool s_waitToggleConfirm(const char* itemName, bool currentEnabled)
{
    // 等当前按键松开（进函数时可能还按着）
    while (buttonIsPressed(BTN_CENTER)) {vTaskDelay(pdMS_TO_TICKS(10));}
    s_showTogglePrompt(itemName, currentEnabled);  // 显示状态和提示页面

    bool centerLastState = false;  // 上次按键状态（检测边沿用）
    bool overlayStarted = false;   // 进度条是否已经在显示
    uint32_t pressStartMs = 0;     // 按下的起始时刻（算按了多久）
    const uint32_t enterMs = appsMillisNow(); // 进函数时刻（超时保护用）

    while (true) {
        // 深睡请求/超时保护：避免按钮任务停摆时菜单任务被此循环永久阻塞
        if (sleepManagerExitRequested() || (appsMillisNow() - enterMs) > 30000) {
            if (overlayStarted) {lcdPopOverlayFrame();}  // 恢复被覆盖的画面
            return false;
        }
        const uint32_t now = appsMillisNow();  // 当前时间戳（毫秒）
        const bool centerPressed = buttonIsPressed(BTN_CENTER);  // 当前按键状态

        if (centerPressed && !centerLastState) {  // 从"松开"变成"按"的瞬间
            pressStartMs = now;  // 记录按下时刻
            overlayStarted = false;  // 重置进度条标志
        }

        // 按住中——算已按多久
        if (centerPressed) {
            const uint32_t pressDurationMs = now - pressStartMs;  // 已按多久（毫秒）
            // 按住 ≥ 300ms 才显示进度条
            if (!overlayStarted && pressDurationMs >= kToggleProgressStartMs) {
                overlayStarted = true;
                lcdPushOverlayFrame();  // 备份当前画面
                lcdClear();  // 清除当前画面
                renderHoldProgressBar("Hold to toggle", 0);  // 画进度条
            }
            // 更新进度条（算进度百分比（300ms→1800ms 之间线性增长））
            if (overlayStarted) {
                // 进度条内已经过了多久——减去前 300ms（进度条还没出现的阶段）
                const uint32_t progressElapsed = pressDurationMs - kToggleProgressStartMs;
                // 进度条的总时长
                const uint32_t progressWindow = kToggleTriggerMs - kToggleProgressStartMs;
                // 百分比 = 已走 ÷ 总长 × 100
                const uint32_t rawPercent = (progressWindow == 0) ? 100U : ((progressElapsed * 100U) / progressWindow);
                // 限制在 0-100% 范围
                const uint8_t percent = static_cast<uint8_t>(rawPercent > 100U ? 100U : rawPercent);
                renderHoldProgressBar("Hold to toggle", percent);  // 画进度条
                // 按住按住 ≥ 1800ms → 触发恢复画面 + 返回 true
                if (pressDurationMs >= kToggleTriggerMs) {
                    lcdPopOverlayFrame();   // 恢复被覆盖的画面
                    return true;
                }
            }
        }
        // 松手了（取消——没按够 1800ms）
        if (!centerPressed && centerLastState) {
            if (overlayStarted) {lcdPopOverlayFrame();} // 恢复被覆盖的画面
            buzzerPlayBackSound();  // 播放"取消"音效
            return false;
        }

        centerLastState = centerPressed;  // 更新上次按键状态
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// 画亮度调节的显示页
void s_renderBrightnessScreen()
{
    char buf[16];  // 临时缓冲区
    // "加半再除"技巧，让结果更接近真实百分比
    snprintf(buf, sizeof(buf), "%d%%", (brightness * 100 + 127) / 255);
    lcdText("Brightness:", 1);
    lcdText(buf, 2);
}

// 画电池信息页
void s_renderBatteryInfoScreen()
{
    // ADC 粗测电量（替代 BQ27421）
    const uint32_t mv = batteryAdcReadVoltageMv();  // 读电池电压
    const uint8_t pct = batteryAdcReadPercent();    // 读电池百分比
    char line1[17], line2[17]; // 缓冲区
    snprintf(line1, sizeof(line1), "%umV", static_cast<unsigned>(mv));
    snprintf(line2, sizeof(line2), "%u%% ADC", static_cast<unsigned>(pct));
    lcdText(line1, 1);  // 3850mV
    lcdText(line2, 2);  // 50% ADC
}

// 获取 WiFi 的 IP 地址字符串
std::string s_getStationIpString()
{
    // 拿到 WiFi STA 接口的句柄——"WIFI_STA_DEF" 是 WiFi 工作站接口的固定名称
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ipInfo{};  // 声明 IP 信息结构体（清零初始化）
    // 接口存在 且 查询成功才有ip可以取
    if (netif != nullptr && esp_netif_get_ip_info(netif, &ipInfo) == ESP_OK) {
        char buf[16];
        snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ipInfo.ip));
        return std::string(buf);
    }
    return std::string("0.0.0.0");  // 查不到ip就返回占位符
}

// 画连接信息页
void s_renderConnectInfoScreen()
{
    // WiFi 连上了
    if (wifiLinkIsConnected()) {
        WifiCredentials creds;
        // 读 WiFi 名字
        const std::string ssid = wifiLinkLoadCredentials(creds) ? creds.ssid : std::string();
        lcdText("SSID:" + ssid, 1);
        lcdText("IP:" + s_getStationIpString(), 2); // 显示 IP 地址
    }
    else {
        lcdText("Not Connected", 1);
        lcdText("C:Back", 2);
    }
}

}  // namespace

// 进入亮度调节界面
void enterBrightnessInterface()
{
    s_brightnessScreen = BrightnessScreenState{};  // 状态归
    s_brightnessScreen.active = true;  // 标记"在这个页面"
    s_brightnessScreen.lastBrightness = brightness;  // 记录当前亮度
    enterAppInterface(handleBrightnessInterface, false); // 进应用界面
    globalButtonDelay(FIRST_TIME_DELAY);  // 延时
    s_renderBrightnessScreen();  // 画亮度调节的显示页
}

// 切换音效开关的"总指挥"
void _toggleSoundEffects()
{
    const bool currentEnabled = buzzerIsUiSoundEnabled(); // 读当前状态（开/关）
    // 等用户确认（长按进度条）
    if (!s_waitToggleConfirm("SoundFX", currentEnabled)) {return;}
    // 上面的过了代表要换设置
    const bool enabled = !currentEnabled;   // 取反
    buzzerSetUiSoundEnabled(enabled);       // 设置音效开关状态
    configStoreSaveSoundEffects(enabled);   // 存 NVS
    if (enabled) {buzzerPlaySelectSound();} // 播放"选择"音效
    s_showTogglePrompt("SoundFX", enabled); // 刷新显示
    LOG_SYSTEM_INFO("Sound effects %s", enabled ? "enabled" : "disabled");
    vTaskDelay(pdMS_TO_TICKS(500));
}

// 清除 WiFi 配置 + 重启
void _resetWifi()
{
    wifiLinkClearCredentials();   // 清除 WiFi 配置
    lcdText("WiFi cleared", 1);
    lcdText("Rebooting...", 2);
    LOG_SYSTEM_INFO("WiFi config cleared, restarting...");
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();   // 重启系统（重启后开机流程走一遍，WiFi 没有凭据 → 提示配网）
}

// 进入连接信息界面
void enterConnectInfoInterface()
{
    s_connectInfoScreen = ConnectInfoScreenState{};  // 状态归零（清掉上次残留）
    s_connectInfoScreen.active = true;  // 标记"在这个页面"
    // 把上次刷新时刻设成 2 秒前（下一帧立刻满足"距上次≥2秒"的条件→立即刷新一次
    s_connectInfoScreen.lastRefreshMs = appsMillisNow() - 2000; 
    enterAppInterface(handleConnectInfoInterface, true); // 进应用界面
    globalButtonDelay(FIRST_TIME_DELAY);
    s_renderConnectInfoScreen();   // 消抖 + 画初始画面（SSID + IP）
}

// 进入电池信息界面
void enterBatteryInfoInterface()
{
    s_batteryInfoScreen = BatteryInfoScreenState{};  // 状态归零（清掉上次残留）
    s_batteryInfoScreen.active = true;  // 标记"在这个页面"
    // 把上次更新时刻设成 10 秒前（触发立即刷新）
    s_batteryInfoScreen.lastBatteryUpdate = appsMillisNow() - 10000;
    enterAppInterface(handleBatteryInfoInterface, false); // 进应用界面
    globalButtonDelay(FIRST_TIME_DELAY);
    s_renderBatteryInfoScreen();  // 画初始画面（电压+电量）
}

// 重启系统
void _rebootSystem()
{
    lcdText("Rebooting...", 1);
    lcdText("", 2);
    LOG_SYSTEM_INFO("System rebooting...");
    vTaskDelay(pdMS_TO_TICKS(400));
    esp_restart();  // 重启系统
}

// 亮度调节界面的帧处理
void handleBrightnessInterface()
{
    if (!s_brightnessScreen.active) {return;}

    const uint32_t nowMs = appsMillisNow();  // 读当前时间（毫秒）
    // 判断是否已请求退出
    if (s_brightnessScreen.exitPending) {
        // 已请求退出，等待 500ms 后退出（让用户看到"Brightness saved"提示再退出）
        if (static_cast<int32_t>(nowMs - s_brightnessScreen.exitAtMs) >= 0) {
            s_brightnessScreen.active = false;
            exitAppInterface(FIRST_TIME_DELAY);
        }
        return;
    }
    // 处理按钮事件（左减少）
    if (isButtonReadyToRespond(BTN_LEFT, 10)) {
        buzzerPlayNavigateSound();  // 提示音
        changeBrightness(-1);  // 亮度减1
    }
    // 处理按钮事件（右增加）
    if (isButtonReadyToRespond(BTN_RIGHT, 10)) {
        buzzerPlayNavigateSound();
        changeBrightness(1);
    }
    // 亮度改变了才更新显示
    if (brightness != s_brightnessScreen.lastBrightness) {
        s_brightnessScreen.lastBrightness = brightness;
        s_renderBrightnessScreen();
    }
    // 中键显示"已设置" + 500ms 后退出
    if (isButtonReadyToRespond(BTN_CENTER, BUTTON_DEBOUNCE_DELAY)) {
        buzzerPlaySelectSound();  // 播放"选择"音效
        lcdText("Brightness Set", 1);
        lcdText("Back to Menu", 2);
        s_brightnessScreen.exitPending = true;  // 退出标志
        s_brightnessScreen.exitAtMs = nowMs + 500;  // 记录退出时间（500ms 后）
    }
}

// 电池信息页的帧处理
void handleBatteryInfoInterface()
{
    if (!s_batteryInfoScreen.active) {return;} // 不在页面就不干活
    // 中键退出
    if (appHandleCenterExit()) {
        s_batteryInfoScreen.active = false;
        return;
    }
    // 每 10 秒刷新一次电池数据（ADC 读数不用每帧都读——限频省开销）
    if (appShouldRunPeriodic(s_batteryInfoScreen.lastBatteryUpdate, 10000U)) {s_renderBatteryInfoScreen();} // 刷新显示
}

// 连接信息页的帧处理
void handleConnectInfoInterface()
{
    if (!s_connectInfoScreen.active) {return;}
    // 中键退出
    if (appHandleCenterExit()) {
        s_connectInfoScreen.active = false;
        return;
    }
    // 每 2 秒刷新一次连接信息（距上次≥2秒，2 秒）
    if (appShouldRunPeriodic(s_connectInfoScreen.lastRefreshMs, 2000U)) {s_renderConnectInfoScreen();} // 刷新显示
}
