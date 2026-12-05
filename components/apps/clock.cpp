#include "clock.h"

#include <cstdio>
#include <ctime>

#include "button.h"
#include "buzzer.h"
#include "lcd_driver.h"
#include "logger.h"
#include "menu.h"
#include "time_sync.h"

#include "apps_internal.h"

namespace {

// 内部界面处理/刷新：handle* 作为 enterAppInterface 的函数指针，
// 前置声明供 enterClockInterface 在定义前取函数指针
void handleClockInterface();
void updateClockScreen();

// 2025-12-17 18:40 GMT+8：早于此时间的 RTC 时间视为无效
constexpr time_t kRtcValidAfterSec = 1765967312;

bool s_clockIsNewInterface = false;
uint32_t s_lastClockDisplayUpdate = 0;
uint32_t s_lastClockFailSoundMs = 0;

void s_playClockFailSoundThrottled(uint32_t intervalMs = 2000)
{
    const uint32_t now = appsMillisNow();
    if (now - s_lastClockFailSoundMs < intervalMs) {
        return;
    }
    s_lastClockFailSoundMs = now;
    buzzerPlayError();
}

bool s_ensureClockTimeSynced()
{
    if (!(timeSyncGetState() == TIME_SYNC_SUCCESS) && !(getRtcTime().tv_sec > kRtcValidAfterSec)) {
        lcdText("Try time sync", 1);
        lcdText("Please wait", 2);
        ensureTimeSyncTaskRunning();
        updateTimeSync();
        if (timeSyncGetState() != TIME_SYNC_SUCCESS) {
            LOG_TIME_WARN("Time not synced yet, cannot display");
            lcdText("Time not synced", 1);
            lcdText("", 2);
            s_playClockFailSoundThrottled();
            return false;
        }
    }
    return true;
}

void handleClockInterface()
{
    // 先处理退出，避免在未同步时被前置校验"卡住"
    if (isButtonReadyToRespond(BTN_CENTER, BUTTON_DEBOUNCE_DELAY)) {
        LOG_TIME_INFO("Exit clock interface to menu");
        exitAppInterface(FIRST_TIME_DELAY);
        return;
    }

    if (!s_ensureClockTimeSynced()) {
        exitAppInterface(FIRST_TIME_DELAY);
        return;
    }

    if (appsMillisNow() - s_lastClockDisplayUpdate > 1000 || s_clockIsNewInterface) {
        s_clockIsNewInterface = false;
        updateClockScreen();
        s_lastClockDisplayUpdate = appsMillisNow();
    }
}

void updateClockScreen()
{
    // 检查 NTP 是否已同步，或 RTC 时间是否有效（晚于 2025-12-17）
    const bool timeValid =
        (timeSyncGetState() == TIME_SYNC_SUCCESS) || (getRtcTime().tv_sec > kRtcValidAfterSec);

    if (timeValid) {
        struct tm localTimeInfo;
        timeSyncGetLocalTime(&localTimeInfo);
        if (localTimeInfo.tm_year > (2016 - 1900)) {
            char timeBuf[17];
            char dateBuf[17];

            // 格式化时间
            strftime(timeBuf, sizeof(timeBuf), "    %H:%M:%S", &localTimeInfo);

            // 格式化日期和星期
            strftime(dateBuf, sizeof(dateBuf), "   %m/%d  %a", &localTimeInfo);

            lcdText(dateBuf, 2);   // 第 2 行显示日期 + 星期
            lcdText(timeBuf, 1);   // 第 1 行显示时间
        } else {
            lcdText("Time Error", 1);
            lcdText(" ", 2);
            LOG_TIME_ERROR("Failed to get local time for clock display");
            s_playClockFailSoundThrottled();
        }
    } else {
        lcdText("Can't get Time", 1);
        lcdText("Check network", 2);
        LOG_TIME_WARN("Time not synced yet, cannot display clock");
        s_playClockFailSoundThrottled();
        exitAppInterface(FIRST_TIME_DELAY);
    }
}

}  // namespace

void enterClockInterface()
{
    s_clockIsNewInterface = true;
    enterAppInterface(handleClockInterface, false);
}
