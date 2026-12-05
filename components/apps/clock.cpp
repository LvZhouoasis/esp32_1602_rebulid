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

// 2025-12-17 18:40 GMT+8：早于此时间的 RTC 时间视为无效
constexpr time_t kRtcValidAfterSec = 1765967312;

bool s_clockIsNewInterface = false; // 是否新界面（用需要首帧刷新）
uint32_t s_lastClockDisplayUpdate = 0;  // 上次更新显示时间戳（毫秒）
uint32_t s_lastClockFailSoundMs = 0; // 上次播放失败音时间戳（毫秒）

// 同步失败音的限流播放器
void s_playClockFailSoundThrottled(uint32_t intervalMs = 2000)
{
    const uint32_t now = appsMillisNow();  // 当前时间戳（毫秒）
    // 距上次播放不到2秒，不播放
    if (now - s_lastClockFailSoundMs < intervalMs) {return;}
    s_lastClockFailSoundMs = now;  // 更新上次播放时间戳
    buzzerPlayError(); // 播放失败音
}

// 检查NTP同步以及RTC是否可信，不显示假时间
// updateTimeSync() 是非阻塞的，这里用轮询重试等最多 5 秒，给同步一点时间
bool s_ensureClockTimeSynced()
{
    // NTP 已同步 或 RTC 时间可信 → 直接通过
    if ((timeSyncGetState() == TIME_SYNC_SUCCESS) || (getRtcTime().tv_sec > kRtcValidAfterSec)) {
        return true;
    }

    // 需要等待 NTP 同步
    lcdText("Try time sync", 1);  // 屏幕显示提示信息
    lcdText("Please wait", 2);

    // 轮询等待：每 500ms 推进一次同步，最多 5 秒
    for (int attempt = 0; attempt < 10; ++attempt) {
        updateTimeSync();  // 主动推进 NTP 同步（非阻塞）
        if (timeSyncGetState() == TIME_SYNC_SUCCESS) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    // 5 秒后仍失败
    LOG_TIME_WARN("Time not synced after 5s, cannot display");
    lcdText("Time not synced", 1);
    lcdText("", 2);
    s_playClockFailSoundThrottled();  // 播放失败音
    return false;
}

}  // namespace

// 进入时钟界面的入口
void enterClockInterface()
{
    s_clockIsNewInterface = true;  // 标记进入新界面
    // 进入时钟2界面
    enterAppInterface(handleClockInterface, false);
}

// 处理时钟界面状态机，每帧调用
void handleClockInterface()
{
    // 先处理退出，避免在未同步时被前置校验"卡住"
    if (isButtonReadyToRespond(BTN_CENTER, BUTTON_DEBOUNCE_DELAY)) {
        LOG_TIME_INFO("Exit clock interface to menu");
        exitAppInterface(FIRST_TIME_DELAY);
        return;
    }
    // 如果NTP没同步了或RTC不可信就退出
    if (!s_ensureClockTimeSynced()) {
        exitAppInterface(FIRST_TIME_DELAY);
        return;
    }
    // 距上次刷新 > 1 秒 或 刚进界面 → 刷新显示 + 清"新界面"标志 + 更新时刻
    if (appsMillisNow() - s_lastClockDisplayUpdate > 1000 || s_clockIsNewInterface) {
        s_clockIsNewInterface = false;
        updateClockScreen();  // 刷新时间显示
        s_lastClockDisplayUpdate = appsMillisNow();
    }
}

// 时钟的画屏函数，取时间、格式化、显示
void updateClockScreen()
{
    // 检查 NTP 是否已同步，或 RTC 时间是否有效（晚于 2025-12-17）
    const bool timeValid =
        (timeSyncGetState() == TIME_SYNC_SUCCESS) || (getRtcTime().tv_sec > kRtcValidAfterSec);
    // 时间可信
    if (timeValid) {
        struct tm localTimeInfo;  // 临时结构体
        timeSyncGetLocalTime(&localTimeInfo); // 获取本地时间
        if (localTimeInfo.tm_year > (2016 - 1900)) { // 确认年份
            char timeBuf[17];
            char dateBuf[17];

            // 格式化时间
            strftime(timeBuf, sizeof(timeBuf), "    %H:%M:%S", &localTimeInfo);

            // 格式化日期和星期
            strftime(dateBuf, sizeof(dateBuf), "   %m/%d  %a", &localTimeInfo);

            lcdText(dateBuf, 2);   // 第 2 行显示日期 + 星期
            lcdText(timeBuf, 1);   // 第 1 行显示时间
        }
        // 年份不对
        else {
            lcdText("Time Error", 1);
            lcdText(" ", 2);
            LOG_TIME_ERROR("Failed to get local time for clock display");
            s_playClockFailSoundThrottled();  // 错误音效
        }
    }
    // 时间不可信走错误路径
    else {
        lcdText("Can't get Time", 1);
        lcdText("Check network", 2);
        LOG_TIME_WARN("Time not synced yet, cannot display clock");
        s_playClockFailSoundThrottled();
        exitAppInterface(FIRST_TIME_DELAY);
    }
}
