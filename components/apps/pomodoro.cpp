#include "pomodoro.h"

#include <cstdio>

#include "button.h"
#include "buzzer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lcd_driver.h"
#include "logger.h"
#include "menu.h"
#include "ui/hold_progress.h"

#include "apps_internal.h"

namespace {

// 番茄钟的节奏
constexpr uint32_t kWorkSeconds = 25U * 60U;  // 工作时长（25 分钟倒计时）
constexpr uint32_t kBreakSeconds = 5U * 60U;  // 休息时长（5 分钟倒计时）
// 交互和提示
constexpr uint8_t kFlashRounds = 6;  // 闪烁次数（时间到了的闪烁提醒次数）
constexpr uint32_t kHoldProgressStartMs = 300; // 长按进度条开始（侧键按住 300ms）
constexpr uint32_t kSkipTriggerMs = 1800; // 跳过触发（按住 1.8 秒跳过当前番茄阶段）

// 画番茄钟显示页
// 两个参数：isWorkPhase = 是否是工作阶段、remainSeconds = 还剩几秒
void renderPomodoroScreen(bool isWorkPhase, uint32_t remainSeconds)
{
    const uint32_t minutes = remainSeconds / 60U;  // 计算分钟数
    const uint32_t seconds = remainSeconds % 60U;  // 计算秒数

    char line1[32];  // 第一行缓冲区
    char line2[17];  // 第二行缓冲区
    // 拼第一行：工作阶段或休息阶段 + 分钟数秒数（例：拼第一行："Work 24:35" 或 "Break 04:58"）
    snprintf(line1, sizeof(line1), "%s %02lu:%02lu", isWorkPhase ? "Work" : "Break", static_cast<unsigned long>(minutes), static_cast<unsigned long>(seconds));
    // 第二行是操作提示：中键暂停、侧键跳过
    snprintf(line2, sizeof(line2), "C:Pause R:Skip");
    // 上屏
    lcdText(line1, 1);
    lcdText(line2, 2);
}

// 画"暂停中"的番茄钟显示页
// 参数同上：阶段 + 剩余秒数
void renderPomodoroPausedScreen(bool isWorkPhase, uint32_t remainSeconds)
{
    // 取出分秒
    const uint32_t minutes = remainSeconds / 60U;
    const uint32_t seconds = remainSeconds % 60U;

    char line1[32];
    // 拼第一行："W PAUSE 24:35" 或 "B PAUSE 04:58"
    snprintf(line1, sizeof(line1), "%s PAUSE %02lu:%02lu", isWorkPhase ? "W" : "B", static_cast<unsigned long>(minutes), static_cast<unsigned long>(seconds));
    lcdText(line1, 1);
    lcdText("C:Start R:Skip", 2);
}

// "阶段切换"的闪烁提醒（倒计时结束时闪屏 6 下通知用户）
// 参数：nextIsWorkPhase = 下一个阶段是否是工作
void alertPhaseSwitch(bool nextIsWorkPhase)
{
    const int originalBrightness = brightness;   // 记录当前亮度
    // 选提示文字："Start Work"（该工作了）或 "Start Break"（该休息了）
    const char* phaseText = nextIsWorkPhase ? "Start Work" : "Start Break";

    buzzerPlayWarning();  // 播放警告音

    for (uint8_t i = 0; i < kFlashRounds; ++i) {   // 闪烁六次
        setLcdBrightness(255);             // 亮起来
        lcdText(phaseText, 1);             // 显示提示文字
        lcdText("Get Ready", 2);           // 显示提示文字
        vTaskDelay(pdMS_TO_TICKS(120));    // 亮 120ms

        setLcdBrightness(20);              // 暗下去
        lcdClear();                        // 清屏
        vTaskDelay(pdMS_TO_TICKS(120));    // 暗 120ms
    }
    // 恢复亮度——钳位到 0~255 后恢复原亮度（闪烁时临时改了亮度，结束后复原）
    const int clamped = (originalBrightness < 0) ? 0 : ((originalBrightness > 255) ? 255 : originalBrightness);
    setLcdBrightness(static_cast<uint8_t>(clamped));
}

// 番茄钟的完整状态
struct PomodoroState {
    bool active = false;     // 在这个界面吗（帧处理的门卫）
    bool isWorkPhase = true; // 当前阶段：true=工作，false=休息
    bool isPaused = true;    // 暂停了吗（初始就是暂停，等用户按中键开始）
    // 暂停前已经过了几秒（暂停后恢复计时要用）
    uint32_t elapsedBeforePauseSec = 0;
    // 当前阶段的总时长（工作=1500秒，休息=300秒）
    uint32_t phaseDurationSec = kWorkSeconds; 
    //上次显示的剩余秒数（变了才刷新屏幕），UINT32_MAX 是"从没显示过"的初始值（保证第一次必画）
    uint32_t lastRenderedRemain = UINT32_MAX;
    uint32_t phaseStartMs = 0;        // 阶段开始时刻（算"过了多久"用）
    bool rightLastState = false;      // 侧键上次状态（检测按下边沿）
    bool rightOverlayStarted = false; // 侧键进度条是否已经显示
    bool rightSkipTriggered = false;  // 侧键是否已经触发跳过
    uint32_t rightPressStartMs = 0;   // 侧键按下起始时刻（算按了多久）
    bool centerLastState = false;     // 中键上次状态（检测按下边沿）
};

PomodoroState s_pomo;

// 重置番茄钟状态
void s_resetPomodoroState(){s_pomo = PomodoroState{};}

}  // namespace

// 进入番茄钟界面
void enterPomodoroInterface()
{
    s_resetPomodoroState();   // 状态归零
    s_pomo.active = true;     // 标记在这个界面
    s_pomo.phaseStartMs = appsMillisNow();  // 记录阶段开始时刻
    enterAppInterface(handlePomodoroInterface, false);  // 进入应用界面
    globalButtonDelay(FIRST_TIME_DELAY);
    LOG_SYSTEM_INFO("Pomodoro app started");
}

// 番茄钟的帧处理器
void handlePomodoroInterface()
{
    if (!s_pomo.active) {return;}  // 如果不在这个界面，直接返回

    const uint32_t nowMs = appsMillisNow();  // 记录当前时间

    const bool centerState = buttonIsPressed(BTN_CENTER);  // 中键是否按下
    // 中键按下 并 上次中键状态是未按下
    if (centerState && !s_pomo.centerLastState) {
        s_pomo.isPaused = !s_pomo.isPaused;  // 翻转暂停状态
        // 暂停状态
        if (s_pomo.isPaused) {
            // 记录暂停前已经过了几秒（nowMs-phaseStartMs是毫秒差，除以1000转秒）
            const uint32_t elapsedSec = (nowMs - s_pomo.phaseStartMs) / 1000U;
            // 把已过秒数存入 elapsedBeforePauseSec，钳位到 phaseDurationSec
            s_pomo.elapsedBeforePauseSec = (elapsedSec > s_pomo.phaseDurationSec) ? s_pomo.phaseDurationSec : elapsedSec;
            buzzerPlaySelectSound();  // 播放按键音
        }
        // 暂停状态结束，恢复计时（让恢复后的计时从暂停前的位置继续）
        else {
            s_pomo.phaseStartMs = nowMs - (s_pomo.elapsedBeforePauseSec * 1000U);
            buzzerPlaySelectSound();  // 播放按键音
        }
        s_pomo.lastRenderedRemain = UINT32_MAX; // "上次画的剩余秒数"设为脏值，强制下一帧必定重绘
    }
    s_pomo.centerLastState = centerState;  // 记录中键上次状态

    const bool rightState = buttonIsPressed(BTN_RIGHT);  // 侧键是否按下

    if (rightState && !s_pomo.rightLastState) { // 侧键刚按下的瞬间
        s_pomo.rightPressStartMs = nowMs;    // 记录按下时刻
        s_pomo.rightOverlayStarted = false;  // 进度条还没显示
        s_pomo.rightSkipTriggered = false;   // 本次按住还没触发过跳过
    }
    // 侧键正在按住 且 本次按住还没触发过跳过(防止按住不放连续跳过)
    if (rightState && !s_pomo.rightSkipTriggered) {
        // 计算按住时间
        const uint32_t pressDurationMs = nowMs - s_pomo.rightPressStartMs;
        // 进度条还没显示 且 按住时间 ≥ 300ms 弹进度条
        if (!s_pomo.rightOverlayStarted && pressDurationMs >= kHoldProgressStartMs) {
            s_pomo.rightOverlayStarted = true;  // 进度条显示
            lcdPushOverlayFrame();  // 把当前屏幕内容压栈保存
            lcdClear();             // 清空屏幕
            renderHoldProgressBar("Hold R to skip", 0);  // 画进度条
        }
        // 进度条显示,每帧更新进度
        if (s_pomo.rightOverlayStarted) {
            // 进度条已过时间: 进度条的"有效计时"从 300ms 开始，所以减去 300
            const uint32_t progressElapsed = pressDurationMs - kHoldProgressStartMs;
            // 进度条窗口时间 = 1800 - 300 = 1500ms。从 0% 到 100% 需要按住 1500ms
            const uint32_t progressWindow = kSkipTriggerMs - kHoldProgressStartMs; 
            // 计算百分比
            const uint32_t rawPercent = (progressWindow == 0) ? 100U : ((progressElapsed * 100U) / progressWindow);
            // 钳位到 [0, 100]，再转 uint8_t
            const uint8_t percent = static_cast<uint8_t>(rawPercent > 100U ? 100U : rawPercent);

            renderHoldProgressBar("Hold R to skip", percent);  // 画进度条

            // 按住时间 ≥ 1800ms，触发跳过
            if (pressDurationMs >= kSkipTriggerMs) {
                lcdPopOverlayFrame();    // 恢复之前保存的画面
                buzzerPlaySleepSound();  // 播放跳过音效
                s_pomo.isWorkPhase = !s_pomo.isWorkPhase;  // 切换阶段
                s_pomo.phaseDurationSec = s_pomo.isWorkPhase ? kWorkSeconds : kBreakSeconds;  // 更新阶段总时长。工作=1500秒，休息=300秒
                s_pomo.isPaused = false;  // 跳过后自动开始计时
                s_pomo.elapsedBeforePauseSec = 0;  // 清零暂停记录
                s_pomo.phaseStartMs = nowMs;   // 新阶段从现在开始计时
                s_pomo.lastRenderedRemain = UINT32_MAX;  // 脏标记强制重绘
                s_pomo.rightOverlayStarted = false;  // 进度条流程结束
                // 本次按住仅允许触发一次，必须松开后才可再次触发。
                s_pomo.rightSkipTriggered = true;  // 标记本次按住已触发
            }
        }
    }

    // 侧键松开 且 上次侧键状态是按下（刚松开）
    if (!rightState && s_pomo.rightLastState) {
        // 进度条还在显示（按住但没到 1800ms 就松开）
        if (s_pomo.rightOverlayStarted) {
            lcdPopOverlayFrame();                   // 恢复之前保存的画面
            s_pomo.rightOverlayStarted = false;     // 进度条流程结束
            s_pomo.lastRenderedRemain = UINT32_MAX; // 脏标记强制重绘
        }
    }
    s_pomo.rightLastState = rightState;  // 记录右侧键上次状态

    if (s_pomo.rightOverlayStarted) {return;} // 进度条显示期间不画主界面

    // 暂停状态渲染
    if (s_pomo.isPaused) {
        // 暂停时的剩余秒数 = 总时长 − 已过秒数。钳位到 0（防止负数回绕）
        const uint32_t remainPausedSec = (s_pomo.elapsedBeforePauseSec >= s_pomo.phaseDurationSec) ? 0 : (s_pomo.phaseDurationSec - s_pomo.elapsedBeforePauseSec);
        // 只有剩余秒数有变化才重绘
        if (remainPausedSec != s_pomo.lastRenderedRemain) {
            // 画暂停画面
            renderPomodoroPausedScreen(s_pomo.isWorkPhase, remainPausedSec);
            s_pomo.lastRenderedRemain = remainPausedSec;
        }
        return;
    }

    // 运行状态：阶段切换检查
    const uint32_t elapsedSec = (nowMs - s_pomo.phaseStartMs) / 1000U; // 计算当前阶段已过秒数（与暂停分支同样的公式，但这里用于判断是否到时间）
    if (elapsedSec >= s_pomo.phaseDurationSec) {  // 时间到
        s_pomo.isWorkPhase = !s_pomo.isWorkPhase; // 切换阶段
        s_pomo.phaseDurationSec = s_pomo.isWorkPhase ? kWorkSeconds : kBreakSeconds;   // 更新阶段时长
        alertPhaseSwitch(s_pomo.isWorkPhase);  // 执行闪烁 + 蜂鸣提醒
        s_pomo.phaseStartMs = appsMillisNow();   // 新阶段从现在开始计时
        s_pomo.lastRenderedRemain = UINT32_MAX;  // 脏标记强制重绘
        return;
    }

    // 运行状态：正常计时渲染
    // 剩余秒数 = 总时长 − 已过秒数
    const uint32_t remainSec = s_pomo.phaseDurationSec - elapsedSec;
    // 只有剩余秒数有变化才重绘
    if (remainSec != s_pomo.lastRenderedRemain) {
        // 画计时画面
        renderPomodoroScreen(s_pomo.isWorkPhase, remainSec);
        s_pomo.lastRenderedRemain = remainSec;  // 更新剩余秒数
    }
}
