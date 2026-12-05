#pragma once

#include <sys/time.h>
#include <time.h>

// 外部 32.768kHz 晶振开关（焊上晶振后改 true，未焊保持 false）
// 强行开启不存在的晶振会让 RTC 停摆
constexpr bool kUseExt32kCrystal = false;

// 时间同步状态 
enum TimeSyncState {
    TIME_SYNC_IDLE = 0,        // 空闲状态
    TIME_SYNC_IN_PROGRESS,     // 同步进行中
    TIME_SYNC_SUCCESS,         // 同步成功
    TIME_SYNC_FAILED           // 同步失败
};

// 初始化时间管理系统（isSleepWakeup 为 true 表示从深度睡眠唤醒（内部调用 timeSyncRestoreFromWakeup）
void initTime(bool isSleepWakeup);

// 初始化 NTP 精细2时间同步（网络未就绪时直接报错返回） 
void initNtpTimeSync();

// 更新时间同步状态（超时判定 / 周期探测 / 成功落定）
void updateTimeSync();

// 确保时间同步后台任务已启动
void ensureTimeSyncTaskRunning();

// 时间同步后台任务
void timeSyncTask(void* parameter);

// 请求时间同步任务退出（深睡前由 sleep_manager 调用）
void timeSyncRequestStop();

// 获取本地时间
void timeSyncGetLocalTime(struct tm* out);

// 获取当前系统（RTC）时间
timeval getRtcTime();

// 获取当前时间同步状态（取代 extern timeSyncState）
TimeSyncState timeSyncGetState();

// 入睡前保存 RTC 时间戳与 RTC 计数器
void timeSyncNoteSleepEntry();

// 唤醒后用 RTC 数据修正系统时间
bool timeSyncRestoreFromWakeup();