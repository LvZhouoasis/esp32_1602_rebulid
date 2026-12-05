/**
 * @file status_bar_renderer.cpp
 * @brief 主菜单状态栏渲染与状态跟踪（电池 / WiFi / 时间）
 */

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

IconAnimation* s_wifiAnim = nullptr;
IconAnimation* s_spinnerAnim = nullptr;
IconAnimation* s_wrongAnim = nullptr;

uint8_t s_cachedBatterySOC = 0;
uint32_t s_cachedBatteryVoltageMv = 0;
uint32_t s_lastBatteryReadMs = 0;

TimeSyncState s_lastTimeSyncState = TIME_SYNC_IDLE;
WifiState s_lastWifiState = WifiState::Idle;
struct tm s_statusTimeInfo = {};
uint32_t s_lastTimePollMs = 0;

bool s_needsRedraw = true;
bool s_spinnerEnabled = false;
bool s_wifiSearchingEnabled = false;
bool s_wrongEnabled = false;

constexpr uint32_t kBatteryReadIntervalMs = 10000;
constexpr uint32_t kAnimationUpdateIntervalMs = 50;
// 2025-12-17 18:40 GMT+8：早于此时间戳的 RTC 时间视为无效
constexpr time_t kRtcValidAfterSec = 1765967312;

uint32_t s_lastAnimationUpdateMs = 0;

uint32_t nowMs()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

bool shouldShowSpinner(WifiState wifiState, TimeSyncState tsState)
{
    if (tsState == TIME_SYNC_IN_PROGRESS && wifiState == WifiState::Connected) {
        return true;
    }
    return wifiState == WifiState::Connecting;
}

bool shouldShowWifiSearching(WifiState wifiState)
{
    return wifiState == WifiState::Connecting;
}

bool shouldShowWrong(WifiState wifiState)
{
    return wifiState == WifiState::Failed;
}

void syncAnimationEnableStates()
{
    const WifiState wifiState = wifiLinkGetState();
    const TimeSyncState tsState = timeSyncGetState();

    const bool spinnerNow = shouldShowSpinner(wifiState, tsState);
    const bool wifiSearchingNow = shouldShowWifiSearching(wifiState);
    const bool wrongNow = shouldShowWrong(wifiState);

    if (spinnerNow != s_spinnerEnabled) {
        s_spinnerEnabled = spinnerNow;
        animationsSetEnabled("spinner", s_spinnerEnabled);
        s_needsRedraw = true;
    }
    if (wifiSearchingNow != s_wifiSearchingEnabled) {
        s_wifiSearchingEnabled = wifiSearchingNow;
        animationsSetEnabled("wifi_searching", s_wifiSearchingEnabled);
        s_needsRedraw = true;
    }
    if (wrongNow != s_wrongEnabled) {
        s_wrongEnabled = wrongNow;
        animationsSetEnabled("wrong", s_wrongEnabled);
        s_needsRedraw = true;
    }
}

void formatStatusBarTime(char* outBuf, size_t outBufLen)
{
    if (!outBuf || outBufLen == 0) {
        return;
    }
    if (outBufLen < 7) {
        outBuf[0] = '\0';
        return;
    }

    char hmBuf[6] = {0};

    if (timeSyncGetState() == TIME_SYNC_SUCCESS) {
        struct tm nowTm = {};
        timeSyncGetLocalTime(&nowTm);
        strftime(hmBuf, sizeof(hmBuf), "%H:%M", &nowTm);
        snprintf(outBuf, outBufLen, " %s", hmBuf);
        return;
    }

    const timeval rtcTime = getRtcTime();
    if (rtcTime.tv_sec > kRtcValidAfterSec) {
        time_t rtcSec = rtcTime.tv_sec;
        localtime_r(&rtcSec, &s_statusTimeInfo);  // TZ 统一负责 +8
        strftime(hmBuf, sizeof(hmBuf), "%H:%M", &s_statusTimeInfo);
        snprintf(outBuf, outBufLen, " %s", hmBuf);
        return;
    }

    strncpy(outBuf, " --:--", outBufLen);
    outBuf[outBufLen - 1] = '\0';
}

}  // namespace

void statusBarRendererInit()
{
    s_wifiAnim = animationsGet("wifi_searching");
    s_spinnerAnim = animationsGet("spinner");
    s_wrongAnim = animationsGet("wrong");

    if (s_wifiAnim != nullptr) {
        animationsRegister(*s_wifiAnim);
    }
    if (s_spinnerAnim != nullptr) {
        animationsRegister(*s_spinnerAnim);
    }
    if (s_wrongAnim != nullptr) {
        animationsRegister(*s_wrongAnim);
    }

    animationsSetEnabled("wifi_searching", false);
    animationsSetEnabled("spinner", false);
    animationsSetEnabled("wrong", false);

    s_cachedBatterySOC = batteryAdcReadPercent();
    s_cachedBatteryVoltageMv = batteryAdcReadVoltageMv();
    s_lastBatteryReadMs = nowMs();

    s_lastWifiState = wifiLinkGetState();
    s_lastTimeSyncState = timeSyncGetState();
    s_lastTimePollMs = nowMs();
    s_lastAnimationUpdateMs = nowMs();
    syncAnimationEnableStates();
    s_needsRedraw = true;
}

void statusBarRendererTick()
{
    const uint32_t now = nowMs();

    syncAnimationEnableStates();

    if (now - s_lastBatteryReadMs > kBatteryReadIntervalMs) {
        s_cachedBatterySOC = batteryAdcReadPercent();
        s_cachedBatteryVoltageMv = batteryAdcReadVoltageMv();
        s_lastBatteryReadMs = now;
        s_needsRedraw = true;
    }

    // 动画帧最小更新时间为 50ms，避免高频空轮询
    if ((s_spinnerEnabled || s_wifiSearchingEnabled || s_wrongEnabled)
        && now - s_lastAnimationUpdateMs >= kAnimationUpdateIntervalMs) {
        animationsUpdate();
        s_lastAnimationUpdateMs = now;
        if (animationsGetNeedToUpdate()) {
            s_needsRedraw = true;
        }
    }
}

bool statusBarRendererNeedsRedraw()
{
    bool changed = false;

    const WifiState wifiState = wifiLinkGetState();
    const TimeSyncState tsState = timeSyncGetState();

    if (s_lastWifiState != wifiState) {
        s_lastWifiState = wifiState;
        changed = true;
    }
    if (s_lastTimeSyncState != tsState) {
        s_lastTimeSyncState = tsState;
        changed = true;
    }

    const uint32_t now = nowMs();
    if (tsState == TIME_SYNC_SUCCESS && (now - s_lastTimePollMs >= 1000)) {
        s_lastTimePollMs = now;
        struct tm nowTm = {};
        timeSyncGetLocalTime(&nowTm);
        if (s_statusTimeInfo.tm_min != nowTm.tm_min) {
            s_statusTimeInfo = nowTm;
            changed = true;
        }
    }

    // 查询即清：子菜单不调 renderStatusBar 时标志会永久粘滞，导致每帧全屏重绘
    const bool needed = changed || s_needsRedraw;
    s_needsRedraw = false;
    return needed;
}

void renderStatusBar()
{
    lcdSetCursor(0);
    lcdResetCharSlot();

    // 电池段（1602 前 4 列）
    if (s_cachedBatteryVoltageMv >= 2500 && s_cachedBatteryVoltageMv < 4500) {
        lcdCreateCharAuto(iconsGetBatteryLeft(s_cachedBatterySOC));
        lcdCreateCharAuto(iconsGetBatteryRight(s_cachedBatterySOC));

        char tempBuf[5];
        char batteryBuf[5] = {0};
        snprintf(tempBuf, sizeof(tempBuf), "%d%%", s_cachedBatterySOC);

        if (batteryAdcIsCharging() && s_cachedBatterySOC != 100) {
            lcdCreateCharAuto(iconsGet("battery_charging"));
            snprintf(batteryBuf, sizeof(batteryBuf), "%-3s", tempBuf);
        } else {
            snprintf(batteryBuf, sizeof(batteryBuf), "%-4s", tempBuf);
        }
        lcdPrint(batteryBuf);
    } else if (s_cachedBatteryVoltageMv == 0) {
        lcdPrint("--  ");  // 读取失败/尚未读到
    } else {
        lcdCreateCharAuto(iconsGet("dc_left"));
        lcdCreateCharAuto(iconsGet("dc_right"));
        lcdPrint("DC  ");
    }

    lcdPrint(" ");

    // WiFi 段：时间同步进行中时优先显示“转圈 + WiFi”
    const WifiState wifiState = wifiLinkGetState();
    const TimeSyncState tsState = timeSyncGetState();

    if (tsState == TIME_SYNC_IN_PROGRESS && wifiState == WifiState::Connected) {
        if (s_spinnerAnim != nullptr) {
            lcdCreateCharAuto(s_spinnerAnim->frames[s_spinnerAnim->currentFrame]);
        }
        lcdCreateCharAuto(iconsGet("wifi"));
    } else switch (wifiState) {
        case WifiState::Connecting:
            if (s_spinnerAnim != nullptr) {
                lcdCreateCharAuto(s_spinnerAnim->frames[s_spinnerAnim->currentFrame]);
            }
            if (s_wifiAnim != nullptr) {
                lcdCreateCharAuto(s_wifiAnim->frames[s_wifiAnim->currentFrame]);
            }
            break;
        case WifiState::Connected:
            lcdPrint(" ");
            lcdCreateCharAuto(iconsGet("wifi"));
            break;
        case WifiState::Disconnected:
            if (s_spinnerAnim != nullptr) {
                lcdCreateCharAuto(s_spinnerAnim->frames[s_spinnerAnim->currentFrame]);
            }
            lcdCreateCharAuto(iconsGet("wifi"));
            break;
        case WifiState::Failed:
            if (s_wrongAnim != nullptr) {
                lcdCreateCharAuto(s_wrongAnim->frames[s_wrongAnim->currentFrame]);
            }
            lcdCreateCharAuto(iconsGet("wifi"));
            break;
        case WifiState::Idle:
            lcdPrint(" ");
            if (s_spinnerAnim != nullptr) {
                lcdCreateCharAuto(s_spinnerAnim->frames[s_spinnerAnim->currentFrame]);
            }
            break;
        default:
            {
                static int s_lastUnknownWifiState = -1;
                static uint32_t s_lastUnknownWifiLogMs = 0;
                const int stateVal = static_cast<int>(wifiState);
                if (stateVal != s_lastUnknownWifiState && nowMs() - s_lastUnknownWifiLogMs > 1000) {
                    LOG_MENU_WARN("Unknown wifiConnectionState=%d", stateVal);
                    s_lastUnknownWifiState = stateVal;
                    s_lastUnknownWifiLogMs = nowMs();
                }
                if (s_wrongAnim != nullptr) {
                    lcdCreateCharAuto(s_wrongAnim->frames[s_wrongAnim->currentFrame]);
                }
                lcdPrint(" ");
            }
            break;
    }

    lcdPrint(" ");

    char timeBuf[8] = {0};
    formatStatusBarTime(timeBuf, sizeof(timeBuf));
    lcdPrint(timeBuf);

    s_needsRedraw = false;
}
