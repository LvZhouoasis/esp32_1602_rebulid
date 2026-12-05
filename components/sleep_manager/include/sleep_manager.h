#pragma once

// 深睡 = 彻底断电——只留 RTC 域（计时器 + 少量内存）

// 初始化睡眠管理器
void initSleepManager();

/*
 * // 进入深度睡眠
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

// 检查是否从深度睡眠唤醒（从深度睡眠唤醒，false 正常启动）
bool isWakeupFromDeepSleep();

// 询任务退出标志
bool sleepManagerExitRequested();

// 注册深睡前清理钩子（fn 无参无返回的清理函数（如网络/TCP 断开），入睡前按注册顺序执行）
// PreSleep 钩子是关键设计：sleep_manager 不认识 WiFi/TCP——网络清理代码通过 sleepManagerAddPreSleepHook() 注册进来，深睡前自动执行。
void sleepManagerAddPreSleepHook(void (*fn)());
