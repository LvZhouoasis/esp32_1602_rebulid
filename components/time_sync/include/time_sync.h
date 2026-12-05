#pragma once

#include <sys/time.h>
#include <time.h>


/**
 * @file time_sync.h
 * @brief 时间同步组件：NTP 同步状态机 + RTC 时间保存/唤醒恢复
 *
 * 与网络层完全解耦：不 include 任何 connectivity/WiFi 头，
 * 网络就绪性通过 lwIP netif 有无 IP 自行判断。
 * NTP 采用 ESP-IDF 自带 lwIP SNTP（lwip/apps/sntp.h），
 * 时区统一 TZ=CST-8（setenv/tzset）。
 */

/** @brief 时间同步状态 */
enum TimeSyncState {
    TIME_SYNC_IDLE = 0,        /**< 空闲状态 */
    TIME_SYNC_IN_PROGRESS,     /**< 同步进行中 */
    TIME_SYNC_SUCCESS,         /**< 同步成功 */
    TIME_SYNC_FAILED           /**< 同步失败 */
};

/**
 * @brief 初始化时间管理系统
 * @param[in] isSleepWakeup 为 true 表示从深度睡眠唤醒（内部恢复 RTC 时间）
 *
 * 设置时区 TZ=CST-8、启用 32.768kHz 晶振并保持 RTC 域在深睡期间供电
 */
void initTime(bool isSleepWakeup);

/** @brief 更新时间同步状态（超时判定 / 周期探测 / 成功落定） */
void updateTimeSync();

/** @brief 确保时间同步后台任务已启动（幂等，可重复调用） */
void ensureTimeSyncTaskRunning();

/** @brief 请求时间同步任务退出（深睡前由 sleep_manager 调用） */
void timeSyncRequestStop();

/**
 * @brief 获取本地时间
 * @param[out] out 时间有效时填入 localtime 结果；无效时清零
 */
void timeSyncGetLocalTime(struct tm* out);

/** @brief 获取当前系统（RTC）时间 */
timeval getRtcTime();

/** @brief 获取当前时间同步状态（取代 extern timeSyncState） */
TimeSyncState timeSyncGetState();

/** @brief 入睡前保存 RTC 时间戳与 RTC 计数器 */
void timeSyncNoteSleepEntry();
