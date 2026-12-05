#pragma once

/**
 * @file sleep_manager.h
 * @brief 睡眠管理组件：深度睡眠进入与唤醒管理
 *
 * 与网络层完全解耦：网络/TCP 清理由上层通过
 * sleepManagerAddPreSleepHook() 注册进来，本组件不 include 任何 connectivity 头。
 * 单向依赖 time_sync（入睡前保存 RTC 时间）。
 */

/**
 * @brief 初始化睡眠管理器
 *
 * 清除退出标志，释放上次深睡遗留的 GPIO hold 状态，应在系统启动时调用
 */
void initSleepManager();

/**
 * @brief 进入深度睡眠
 *
 * 执行进入深度睡眠前的所有准备工作：
 * 1. 置退出标志（含时间同步任务）
 * 2. buttonRequestStop() 并轮询 button 任务句柄退出
 * 3. 运行 PreSleep 钩子（网络/TCP 清理）
 * 4. timeSyncNoteSleepEntry() 保存 RTC 时间
 * 5. 背光渐暗
 * 6. 蜂鸣器睡眠提示音（等待播完）
 * 7. RGB 灭灯
 * 8. 配置唤醒源（EXT0 / 电源键）
 * 9. esp_deep_sleep_start()
 */
void enterDeepSleep();

/**
 * @brief 检查是否从深度睡眠唤醒
 * @return true 从深度睡眠唤醒，false 正常启动
 */
bool isWakeupFromDeepSleep();

/** @brief 查询任务退出标志（取代 extern volatile bool shouldExitTasks） */
bool sleepManagerExitRequested();

/**
 * @brief 注册深睡前清理钩子
 * @param[in] fn 无参无返回的清理函数（如网络/TCP 断开），入睡前按注册顺序执行
 */
void sleepManagerAddPreSleepHook(void (*fn)());
