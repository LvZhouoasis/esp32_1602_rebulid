// 主菜单状态栏渲染与状态跟踪（电池 / WiFi / 时间）

#include "status_bar_renderer.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include "battery_adc.h"
#include "esp_timer.h"
#include "lcd_driver.h"
#include "logger.h"
#include "time_sync.h"
#include "ui/animations.h"
#include "ui/icons.h"
#include "wifi_link.h"

namespace {

IconAnimation* s_wifiAnim = nullptr;      // 指向wifi动画
IconAnimation* s_spinnerAnim = nullptr;   // 指向加载动画
IconAnimation* s_wrongAnim = nullptr;     // 指向错误（WiFi 连接失败）动画

uint8_t s_cachedBatterySOC = 0;  // 上次读的电量百分比
uint32_t s_cachedBatteryVoltageMv = 0;  // 上次读的电压（毫伏）
uint32_t s_lastBatteryReadMs = 0;  // 上次电量（变了才重画）

TimeSyncState s_lastTimeSyncState = TIME_SYNC_IDLE;  // 上次 NTP 同步状态
WifiState s_lastWifiState = WifiState::Idle;  // 上次 WiFi 状态
struct tm s_statusTimeInfo = {};  // 当前时间（struct tm）
uint32_t s_lastTimePollMs = 0;    // 上次刷新时间的时刻

bool s_needsRedraw = true;      // 脏标记（有变化→置 true→状态栏重画）
bool s_spinnerEnabled = false;  // 加载动画是否在播放
bool s_wifiSearchingEnabled = false;  // WiFi 搜索动画是否在播放
bool s_wrongEnabled = false;  // 错误（WiFi 连接失败）动画是否在播放

constexpr uint32_t kBatteryReadIntervalMs = 10000;    // 电池读取间隔10秒
constexpr uint32_t kAnimationUpdateIntervalMs = 50;   // 动画推进间隔，每50ms检查一次动画换帧
// 2025-12-17 18:40 GMT+8：早于此时间戳的 RTC 时间视为无效
constexpr time_t kRtcValidAfterSec = 1765967312;

uint32_t s_lastAnimationUpdateMs = 0;   // 上次动画换帧的时刻

// 获取当前时间（毫秒）
uint32_t nowMs(){return static_cast<uint32_t>(esp_timer_get_time() / 1000);}

// 是否应该显示加载动画
bool shouldShowSpinner(WifiState wifiState, TimeSyncState tsState)
{
    // WiFi 连上但 NTP 还在同步中需要显示动画
    if (tsState == TIME_SYNC_IN_PROGRESS && wifiState == WifiState::Connected) {return true;}
    return wifiState == WifiState::Connecting;  // WiFi 连接中也需要显示动画
}

// 是否应该显示 WiFi 搜索动画（WiFi 状态 == Connecting → 显示信号搜索）
bool shouldShowWifiSearching(WifiState wifiState){return wifiState == WifiState::Connecting;}

// 是否应该显示错误（WiFi 连接失败）动画（WiFi 状态 == Failed → 显示错误）
bool shouldShowWrong(WifiState wifiState){return wifiState == WifiState::Failed;}

// 动画开关的"同步器"
// 根据当前 WiFi/NTP 状态，决定哪些动画该开、哪些该关
void syncAnimationEnableStates()
{
    const WifiState wifiState = wifiLinkGetState();    // 获取当前 WiFi 状态
    const TimeSyncState tsState = timeSyncGetState();  // 获取当前 NTP 同步状态

    const bool spinnerNow = shouldShowSpinner(wifiState, tsState);  // 判断是否需要显示加载动画
    const bool wifiSearchingNow = shouldShowWifiSearching(wifiState);// 判断是否需要显示 WiFi 搜索动画
    const bool wrongNow = shouldShowWrong(wifiState);  // 判断是否需要显示错误（WiFi 连接失败）动画
    // 加载动画显示状态有变化
    if (spinnerNow != s_spinnerEnabled) {
        s_spinnerEnabled = spinnerNow;  // 更新加载动画状态
        Animations::setEnable("spinner", s_spinnerEnabled);  // 更新加载动画状态
        s_needsRedraw = true;  // 标记状态栏需要重画
    }
    // WiFi 搜索动画显示状态有变化
    if (wifiSearchingNow != s_wifiSearchingEnabled) {
        s_wifiSearchingEnabled = wifiSearchingNow;  // 更新 WiFi 搜索动画状态
        Animations::setEnable("wifi_searching", s_wifiSearchingEnabled); // 更新 WiFi 搜索动画状态
        s_needsRedraw = true;  // 标记状态栏需要重画
    }
    // 错误（WiFi 连接失败）动画显示状态有变化
    if (wrongNow != s_wrongEnabled) {
        s_wrongEnabled = wrongNow;  // 更新错误（WiFi 连接失败）动画状态
        Animations::setEnable("wrong", s_wrongEnabled); // 更新错误（WiFi 连接失败）动画状态
        s_needsRedraw = true;  // 标记状态栏需要重画
    }
}

// 格式化状态栏的时间显示
void formatStatusBarTime(char* outBuf, size_t outBufLen)
{
    if (!outBuf || outBufLen == 0) {return;}  // outBuf 为空 / 长度 0 → 返回
    if (outBufLen < 7) {outBuf[0] = '\0';return;}  // outBuf 长度 < 7 → 返回

    char hmBuf[6] = {0};
    // NTP 同步成功，显示当前时间（HH:MM）
    if (timeSyncGetState() == TIME_SYNC_SUCCESS) {
        struct tm nowTm = {};  // 格式化结构体
        timeSyncGetLocalTime(&nowTm);  // 取精确时间，并且适配结构体
        strftime(hmBuf, sizeof(hmBuf), "%H:%M", &nowTm);  // 把时间结构体格式化成字符串
        snprintf(outBuf, outBufLen, " %s", hmBuf);  // 拼接最终显示字符串
        return;
    }
    // NTP没有同步成功 但是RTC时间可信
    const timeval rtcTime = getRtcTime();   // 	读当前系统时间
    if (rtcTime.tv_sec > kRtcValidAfterSec) {   // 检查秒数 > 2025-12-17
        time_t rtcSec = rtcTime.tv_sec;  // 取出秒数
        localtime_r(&rtcSec, &s_statusTimeInfo);  // 秒数 → 年月日时分秒（struct tm）
        strftime(hmBuf, sizeof(hmBuf), "%H:%M", &s_statusTimeInfo);  // 把时间结构体格式化成字符串
        snprintf(outBuf, outBufLen, " %s", hmBuf);  // 拼接最终显示字符串
        return;
    }
    // 时间不可信时的兜底显示——写入 --:--
    strncpy(outBuf, " --:--", outBufLen);
    outBuf[outBufLen - 1] = '\0';  // 强制补结尾符
}

}  // namespace

// 状态栏的初始化函数
void statusBarRendererInit()
{
    s_wifiAnim = Animations::getAnimation("wifi_searching");  // 获取 WiFi 搜索动画
    s_spinnerAnim = Animations::getAnimation("spinner");      // 获取加载动画
    s_wrongAnim = Animations::getAnimation("wrong");          // 获取错误（WiFi 连接失败）动画
    // 查看是否获取到动画，没有获取到就去注册
    if (s_wifiAnim != nullptr) {Animations::registerAnimation(*s_wifiAnim);}
    if (s_spinnerAnim != nullptr) {Animations::registerAnimation(*s_spinnerAnim);}
    if (s_wrongAnim != nullptr) {Animations::registerAnimation(*s_wrongAnim);}
    // 显式关闭所有动画（初始状态设置）
    Animations::setEnable("wifi_searching", false);
    Animations::setEnable("spinner", false);
    Animations::setEnable("wrong", false);
    // 读取并且记录电池的相关信息
    s_cachedBatterySOC = batteryAdcReadPercent();   // 读取记录电量百分比
    s_cachedBatteryVoltageMv = batteryAdcReadVoltageMv();  // 记录电压
    s_lastBatteryReadMs = nowMs();  // 记录读取电量的时间
    // 记录当前 WiFi 状态
    s_lastWifiState = wifiLinkGetState();  // 记录当前 WiFi 状态
    s_lastTimeSyncState = timeSyncGetState();  // 记录当前 NTP 同步状态
    s_lastTimePollMs = nowMs();  // 记录读取时间的时间
    s_lastAnimationUpdateMs = nowMs();  // 记录动画更新时间
    syncAnimationEnableStates();  // 根据当前 WiFi/NTP 状态开/关动画
    s_needsRedraw = true;  // 标记状态栏需要重画
}

// 状态栏的"每帧心跳"
void statusBarRendererTick()
{
    const uint32_t now = nowMs();  // 获取当前时间

    syncAnimationEnableStates();  // 更新动画状态
    // 电池限频检查——距上次读电池超过 10 秒就读取电池状态
    if (now - s_lastBatteryReadMs > kBatteryReadIntervalMs) {
        s_cachedBatterySOC = batteryAdcReadPercent();  // 电量百分比
        s_cachedBatteryVoltageMv = batteryAdcReadVoltageMv();  // 电压
        s_lastBatteryReadMs = now;  // 记录读取时间
        s_needsRedraw = true;  // 标记状态栏需要重画
    }
    // 至少一个动画在播（全关了就不用推进） 且 距上次推进 ≥ 50ms（动画帧间隔的最小节拍）
    // 动画帧最小更新时间为 50ms，避免高频空轮询
    if ((s_spinnerEnabled || s_wifiSearchingEnabled || s_wrongEnabled)
        && now - s_lastAnimationUpdateMs >= kAnimationUpdateIntervalMs) {
        Animations::update();  // 更新动画状态（无参）
        s_lastAnimationUpdateMs = now;  // 记录动画更新时间
        if (Animations::getNeedToUpdate()) {s_needsRedraw = true;}  // 标记状态栏需要重画
    }
}

// 状态栏的"重画检查器"
bool statusBarRendererNeedsRedraw()
{
    bool changed = false;  // 标记是否有变化

    const WifiState wifiState = wifiLinkGetState();    // 获取当前 WiFi 状态
    const TimeSyncState tsState = timeSyncGetState();  // 获取当前 NTP 同步状态

    if (s_lastWifiState != wifiState) {   // WiFi 状态有变化
        s_lastWifiState = wifiState;
        changed = true;  // 标记状态栏需要重画
    }
    if (s_lastTimeSyncState != tsState) {   // NTP 同步状态有变化
        s_lastTimeSyncState = tsState;
        changed = true;  // 标记状态栏需要重画
    }

    const uint32_t now = nowMs();  // 获取当前时间
    // NTP 同步成功 且 距上次读取时间超过 1 秒就读取时间
    if (tsState == TIME_SYNC_SUCCESS && (now - s_lastTimePollMs >= 1000)) {
        s_lastTimePollMs = now;  // 记录读取时间
        struct tm nowTm = {};  // 初始化时间结构体
        timeSyncGetLocalTime(&nowTm);  // 获取当前时间
        if (s_statusTimeInfo.tm_min != nowTm.tm_min) {  // 分钟有变化（秒变了不用重画，状态栏只显示到分钟）
            s_statusTimeInfo = nowTm;  // 保存当前时间结构体
            changed = true;  // 标记状态栏需要重画
        }
    }

    // 查询即清：子菜单不调 renderStatusBar 时标志会永久粘滞，导致每帧全屏重绘
    // 本轮检测到 WiFi/NTP/时间变了 以及 其他代码置的（init 时、电池更新时）
    const bool needed = changed || s_needsRedraw; 
    s_needsRedraw = false;  // 查询即清（保证每个变化只触发一次重画）
    return needed;  // 返回是否需要重画
}

void renderStatusBar()
{
    lcdSetCursor(0);     // 光变移动到第一行第一个位置
    lcdResetCharSlot();  // 清空字符槽

    // 电池段（1602 前 4 列）
    // 电压正常（2.5V~4.5V）
    if (s_cachedBatteryVoltageMv >= 2500 && s_cachedBatteryVoltageMv < 4500) {
        lcdCreateCharAuto(SystemIcons::getBatteryLeftIcon(s_cachedBatterySOC));  // 画电池左半边
        lcdCreateCharAuto(SystemIcons::getBatteryRightIcon(s_cachedBatterySOC)); // 画电池右半边

        char tempBuf[5];  // 存原始电量字符串
        char batteryBuf[5] = {0};  // 存最终显示字符串
        snprintf(tempBuf, sizeof(tempBuf), "%d%%", s_cachedBatterySOC); // 格式化成字符串
        // 需要显示闪电图标
        if (batteryAdcIsCharging() && s_cachedBatterySOC != 100) {
            lcdCreateCharAuto(SystemIcons::getIcon("battery_charging"));
            snprintf(batteryBuf, sizeof(batteryBuf), "%-3s", tempBuf);
        }
        // 不充电分支
        else {snprintf(batteryBuf, sizeof(batteryBuf), "%-4s", tempBuf);}
        lcdPrint(batteryBuf);  // 把格式化好的电量字符串画到屏幕
    }
    // 读取失败/尚未读到
    else if (s_cachedBatteryVoltageMv == 0) {lcdPrint("--  "); } // 画 "--  "（占位符）
    // 电压异常（不在 2.5~4.5V）
    else {
        // 画 DC 电源图标
        lcdCreateCharAuto(SystemIcons::getIcon("dc_left"));
        lcdCreateCharAuto(SystemIcons::getIcon("dc_right"));
        lcdPrint("DC  ");
    }

    lcdPrint(" ");

    // WiFi 段：时间同步进行中时优先显示“转圈 + WiFi”
    const WifiState wifiState = wifiLinkGetState();
    const TimeSyncState tsState = timeSyncGetState();
    // WiFi 连上了 + NTP 正在同步 → 显示"转圈 + WiFi"
    if (tsState == TIME_SYNC_IN_PROGRESS && wifiState == WifiState::Connected) {
        if (s_spinnerAnim != nullptr) {lcdCreateCharAuto(s_spinnerAnim->frames[s_spinnerAnim->currentFrame]);}
        lcdCreateCharAuto(SystemIcons::getIcon("wifi"));
    }
    else switch (wifiState) {
        // Connecting（连接中）转圈动画 + WiFi 搜索动画
        case WifiState::Connecting:
            if (s_spinnerAnim != nullptr) {lcdCreateCharAuto(s_spinnerAnim->frames[s_spinnerAnim->currentFrame]);}
            if (s_wifiAnim != nullptr) {lcdCreateCharAuto(s_wifiAnim->frames[s_wifiAnim->currentFrame]);}
            break;
        // Connected（已连接）空格 + 静态 WiFi
        case WifiState::Connected:
            lcdPrint(" ");
            lcdCreateCharAuto(SystemIcons::getIcon("wifi"));
            break;
        // Disconnected（断开）	转圈 + 静态 WiFi
        case WifiState::Disconnected:
            if (s_spinnerAnim != nullptr) {lcdCreateCharAuto(s_spinnerAnim->frames[s_spinnerAnim->currentFrame]);}
            lcdCreateCharAuto(SystemIcons::getIcon("wifi"));
            break;
        // Failed（失败）X 闪烁 + 静态 WiFi
        case WifiState::Failed:
            if (s_wrongAnim != nullptr) {lcdCreateCharAuto(s_wrongAnim->frames[s_wrongAnim->currentFrame]);}
            lcdCreateCharAuto(SystemIcons::getIcon("wifi"));
            break;
        // Idle（空闲）空格 + 转圈（还没开始连）
        case WifiState::Idle:
            lcdPrint(" ");
            if (s_spinnerAnim != nullptr) {lcdCreateCharAuto(s_spinnerAnim->frames[s_spinnerAnim->currentFrame]);}
            break;
        // default（未知）	X 闪烁 + 空格	防呆（不该发生的）
        default:
            {
                static int s_lastUnknownWifiState = -1;  // 上次的未知状态值（和本次比对，状态变了才打日志）
                static uint32_t s_lastUnknownWifiLogMs = 0;  // 上次打日志的时刻
                const int stateVal = static_cast<int>(wifiState);  // 当前状态值（局部变量）
                // 状态变了 && 距上次日志 > 1 秒
                if (stateVal != s_lastUnknownWifiState && nowMs() - s_lastUnknownWifiLogMs > 1000) {
                    LOG_MENU_WARN("Unknown wifiConnectionState=%d", stateVal); // 输出日志
                    s_lastUnknownWifiState = stateVal;
                    s_lastUnknownWifiLogMs = nowMs();
                }
                if (s_wrongAnim != nullptr) {lcdCreateCharAuto(s_wrongAnim->frames[s_wrongAnim->currentFrame]);}  // 显示 X 闪烁动画
                lcdPrint(" ");  // 显示空格
            }
            break;
    }

    lcdPrint(" ");   // 显示空格
    // 显示格式化时间
    char timeBuf[8] = {0};
    formatStatusBarTime(timeBuf, sizeof(timeBuf));
    lcdPrint(timeBuf);

    s_needsRedraw = false;  // 画完了，清脏标记
}
