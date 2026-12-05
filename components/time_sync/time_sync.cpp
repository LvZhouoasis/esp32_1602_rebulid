#include "time_sync.h"

#include <atomic>
#include <cstdlib>
#include <cstring>

#include "esp_attr.h"
#include "esp_private/esp_clk.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "logger.h"
#include "lwip/apps/sntp.h"
#include "esp_netif.h"
#include "soc/rtc.h"

namespace {

constexpr unsigned long kTimeSyncTimeoutMs = 30000;  // 同步超时（发起 NTP 后 30 秒还没成功就算失败）
constexpr unsigned long kTimeSyncRetryIntervalMs = 1000;  // 重试间隔（每隔 1 秒问一次"NTP 好了吗"）
constexpr unsigned long kTimeSyncRetryAfterFailureMs = 15000;  // 失败后的冷却期（失败后等 15 秒再发起新一轮同步）

/* 
RTC_DATA_ATTR —— 深睡不断电的内存
普通变量深睡后RAM 清空、数据归零。RTC_DATA_ATTR 告诉编译器：把这两个变量放进 RTC 域（深睡时保持供电的特殊内存区），睡眠期间数据不丢，唤醒后还能读到睡前存的值。
*/
RTC_DATA_ATTR struct timeval s_sleepEnterTime;   // 入睡前的系统时间
RTC_DATA_ATTR uint64_t s_sleepEnterRtcTime = 0;  // 入睡前的 RTC 计数器（和醒来的RTC做差值计算出睡眠时长）

std::atomic<TimeSyncState> s_state{TIME_SYNC_IDLE};  // 同步状态
unsigned long s_syncStartTimeMs = 0;           // 本轮同步发起时刻（算超时用）
unsigned long s_lastAttemptMs = 0;             // 上次尝试时刻（重试间隔控制）
unsigned long s_lastRetryAfterFailureMs = 0;   // 上次失败时刻（15 秒冷却期控制）
std::atomic<bool> s_stopRequested{false};      // 停机请求标志（深睡前停 NTP 任务）
TaskHandle_t s_timeSyncTaskHandle = nullptr;   // 后台同步任务句柄

// 获取当前时间（毫秒）
unsigned long s_nowMs() {return static_cast<unsigned long>(esp_timer_get_time() / 1000);}

// 在 TCP/IP 核心线程中检查是否有已获取 IP 的活跃网络接口
esp_err_t s_checkNetifReadyCb(void* ctx)
{
    bool* out = static_cast<bool*>(ctx);
    for (esp_netif_t* n = esp_netif_next_unsafe(nullptr); n != nullptr; n = esp_netif_next_unsafe(n)) {
        // 接口已激活 且 有 IP 地址（不是 0.0.0.0）——DHCP 分配完成
        if (esp_netif_is_netif_up(n)) {
            esp_netif_ip_info_t ip;
            if (esp_netif_get_ip_info(n, &ip) == ESP_OK && ip.ip.addr != 0) {
                *out = true;
                return ESP_OK;
            }
        }
    }
    return ESP_OK;
}

// 探测网络是否已获得 IP
// 通过 esp_netif_tcpip_exec 在 TCP/IP 核心线程中安全遍历，避免无锁遍历 netif_list
bool s_isNetworkReady()
{
    bool ready = false;
    esp_netif_tcpip_exec(s_checkNetifReadyCb, &ready);
    return ready;
}

// 探测时间是否可信
bool s_tryGetLocalTime(struct tm* out)
{
    time_t now = 0;  // 临时放时间的变量
    time(&now);   // 读当前系统时间
    if (now < 1609459200) {return false;}  // 2021-01-01 之前视为尚未同步
    localtime_r(&now, out);  // 把秒数翻译成年月日时分秒（struct tm）
    // struct tm 的 tm_year 字段存的是"距 1900 年的年数"
    return out->tm_year > (2016 - 1900);  // 双重保险：年份要 > 2016 才算可信
}

}  // namespace

// 初始化函数
void initTime(bool isSleepWakeup)
{
    // 统一时区：设置 POSIX TZ 为 UTC+8
    setenv("TZ", "CST-8", 1);  // // 设环境变量 TZ = UTC+8
    tzset();  // 应用时区

    // 外部 32.768kHz 晶振（焊上后把 time_sync.h 的 kUseExt32kCrystal 改 true）
    // 未焊晶振时硬切 32K_XTAL 会让 RTC 停摆，故默认保持内部 RC。
    if constexpr (kUseExt32kCrystal) {
        rtc_clk_32k_enable(true);
        vTaskDelay(pdMS_TO_TICKS(100));  // 等待晶振稳定
        rtc_clk_slow_freq_set(RTC_SLOW_FREQ_32K_XTAL);
    }

    // 确保 RTC 域在深度睡眠时保持供电（保持 RTC 时钟运行）
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    /*
    宏                              含义
    SOC_PM_SUPPORT_RTC_SLOW_MEM_PD	这颗芯片支持"RTC 慢速内存深睡断电"控制
    SOC_PM_SUPPORT_RTC_FAST_MEM_PD	支持"RTC 快速内存深睡断电"控制
    */
#if SOC_PM_SUPPORT_RTC_SLOW_MEM_PD
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_SLOW_MEM, ESP_PD_OPTION_ON);
#endif
#if SOC_PM_SUPPORT_RTC_FAST_MEM_PD
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_FAST_MEM, ESP_PD_OPTION_ON);
#endif

    // 深睡唤醒回复时间
    if (isSleepWakeup && s_sleepEnterRtcTime > 0) {timeSyncRestoreFromWakeup();} 
    // 正常开机 → 打日志"当前时间"（还没同步，用默认值）
    else {
        struct timeval nowTv{};  // 声明时间结构体（清零初始化）
        gettimeofday(&nowTv, nullptr);  // 把当前时间写进 nowTv
        LOG_SYSTEM_DEBUG("Normal boot, system time: %lld.%06ld s",
                         static_cast<long long>(nowTv.tv_sec), static_cast<long>(nowTv.tv_usec));
    }
    // 诊断信息——打印"RTC 现在用的是哪个时钟源"
    rtc_slow_freq_t rtcSource = rtc_clk_slow_freq_get();
    if (rtcSource == RTC_SLOW_FREQ_32K_XTAL) {LOG_SYSTEM_DEBUG("RTC clock source: External 32.768 kHz crystal");} // 外接 32.768kHz 晶振，高精度
    else if (rtcSource == RTC_SLOW_FREQ_RTC) {LOG_SYSTEM_DEBUG("RTC clock source: Internal 136 kHz RC oscillator");} // 内部 136kHz RC 振荡器，低精度
    else if (rtcSource == RTC_SLOW_FREQ_8MD256) {LOG_SYSTEM_DEBUG("RTC clock source: Internal 17.5 MHz RC oscillator divided by 256");} // 内部 17.5MHz RC 分频，中精度
    else {LOG_SYSTEM_DEBUG("RTC clock source: Internal RC oscillator");} // 其他晶振
    // 打印当前系统运行时长
    uint64_t rtcTimeUs = static_cast<uint64_t>(esp_timer_get_time());
    LOG_SYSTEM_DEBUG("Current absolute time: %llu us", static_cast<unsigned long long>(rtcTimeUs));
}

// 启动 NTP 时间同步——配置 NTP 服务器地址、发起对时请求
void initNtpTimeSync()
{
    LOG_TIME_DEBUG("initNtpTimeSync called, checking network status...");

    // 网络没就绪
    if (!s_isNetworkReady()) {  LOG_TIME_ERROR("Network not ready, cannot sync time");return;}
    LOG_TIME_DEBUG("Network ready, checking sync state...");
    // 已经同步
    if (s_state == TIME_SYNC_SUCCESS) {LOG_TIME_WARN("Time already synced");return;}
    // 正在同步
    if (s_state == TIME_SYNC_IN_PROGRESS) {LOG_TIME_WARN("Time sync already in progress");return;}
    LOG_TIME_INFO("Initializing time sync...");

    // 先 stop 保证幂等：失败退避重试时会再次进入本函数
    sntp_stop();  // 停止旧的 SNTP 实例
    sntp_setoperatingmode(SNTP_OPMODE_POLL); // 轮询模式（定期问时间服务器）
    sntp_setservername(0, "ntp.aliyun.com"); // 主服务器（阿里云）
#if SNTP_MAX_SERVERS > 1  // 备用 1
    sntp_setservername(1, "ntp1.aliyun.com");
#endif
#if SNTP_MAX_SERVERS > 2  // 备用 2（国家授时中心）
    sntp_setservername(2, "ntp.ntsc.ac.cn");
#endif
    sntp_init();  // 初始化 NTP 客户端

    s_state = TIME_SYNC_IN_PROGRESS;  // 标记为同步中
    s_syncStartTimeMs = s_nowMs();    // 记录发起时刻
    s_lastAttemptMs = s_syncStartTimeMs;  // 记录上次尝试时刻
    LOG_TIME_DEBUG("NTP servers configured, waiting for response...");
}

// 更新时间同步状态（超时判定 / 周期探测 / 成功落定）
void updateTimeSync()
{
    // 状态不是"同步中" 或 网络没就绪 → 直接返回（不打日志，防刷屏）
    if (s_state != TIME_SYNC_IN_PROGRESS || !s_isNetworkReady()) {return;}

    const unsigned long now = s_nowMs();  // 获取当前时间

    // 检查超时（发起同步已超 30 秒）
    if (now - s_syncStartTimeMs > kTimeSyncTimeoutMs) {
        LOG_TIME_WARN("Sync timeout after %lu seconds", kTimeSyncTimeoutMs / 1000UL);
        s_state = TIME_SYNC_FAILED;  // 超时改状态为失败
        s_lastRetryAfterFailureMs = now;  // 记录失败时刻（15 秒冷却期）
        return;
    }

    // 每秒尝试一次
    if (now - s_lastAttemptMs > kTimeSyncRetryIntervalMs) {
        s_lastAttemptMs = now;   // 记录上次尝试时刻

        struct tm localTimeInfo;
        if (s_tryGetLocalTime(&localTimeInfo)) {  // 探测时间是否可信
            LOG_TIME_INFO("NTP Time Synced successfully!");
            s_state = TIME_SYNC_SUCCESS;  // 修改状态
            // 取一次原始时间戳（距1970的秒数）
            time_t unixTimestamp = time(nullptr);  
            LOG_TIME_DEBUG("UNIX Timestamp (UTC): %lld", static_cast<long long>(unixTimestamp));  // 打印原始秒数（调试用）
            // 打印同步花了多久（现在 - 发起时刻）
            LOG_TIME_DEBUG("Time sync took %lu ms", now - s_syncStartTimeMs);
            char timeStr[64]; 
            // 把 tm 结构体格式化成字符串（"2025-01-15 14:30:00"）
            strftime(timeStr, sizeof(timeStr), "%Y-%m-%d %H:%M:%S", &localTimeInfo);
            LOG_TIME_INFO("Current time: %s", timeStr);
        }
        // 没同步好
        else {LOG_TIME_INFO("Waiting for NTP response...");}
    }
}

// NTP 同步的后台任务——死循环巡逻，管理同步状态机的全生命周期
void timeSyncTask(void* parameter)
{
    LOG_TIME_DEBUG("Time sync background task started");

    // 若调用方传入 TaskHandle_t*，则在退出前清空，便于避免重复创建任务
    TaskHandle_t* handlePtr = static_cast<TaskHandle_t*>(parameter); // 记住自己的句柄指针（退出前清空，防重复创建）

    // 等待网络完全就绪
    vTaskDelay(pdMS_TO_TICKS(500));
    LOG_TIME_DEBUG("Starting time sync loop...");

    while (!s_stopRequested) {  // 没收到停机请求
        const bool netReady = s_isNetworkReady();  // 检查网络是否就绪
        const unsigned long now = s_nowMs();       // 获取当前时间（毫秒）

        if (!netReady) {  // 网络没准备
            // 掉线后恢复到空闲，等待重连后再发起同步
            if (s_state == TIME_SYNC_IN_PROGRESS || s_state == TIME_SYNC_FAILED) {s_state = TIME_SYNC_IDLE;}
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        if (s_state == TIME_SYNC_SUCCESS) {
            // 已同步后低频巡检，降低后台开销
            vTaskDelay(pdMS_TO_TICKS(10000));
            continue;
        }

        if (s_state == TIME_SYNC_IDLE) {initNtpTimeSync();}  // 空闲状态，发起新一轮同步
        else if (s_state == TIME_SYNC_IN_PROGRESS) {updateTimeSync();}  // 同步中，更新状态（查进度/超时）
        else if (s_state == TIME_SYNC_FAILED) {  // 同步失败，等待冷却期后重试
            // 失败后退避重试，保证“自动同步”可持续恢复
            if (now - s_lastRetryAfterFailureMs >= kTimeSyncRetryAfterFailureMs) {
                LOG_TIME_WARN("Retrying NTP sync after previous failure...");
                s_state = TIME_SYNC_IDLE;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    LOG_TIME_INFO("Time sync task exiting due to sleep request");

    if (handlePtr != nullptr) {*handlePtr = nullptr;}  // 清空句柄指针，避免重复创建任务
    vTaskDelete(NULL);  // 删除本任务
}

// 确保 NTP 同步后台任务在运行
void ensureTimeSyncTaskRunning()
{
    // 已请求停止（深睡前）则禁止重建：泵任务每帧会调到这里
    if (s_timeSyncTaskHandle != nullptr || s_stopRequested.load()) {return;}
    // 创建任务
    if (xTaskCreatePinnedToCore(timeSyncTask, "TimeSync", 4096, &s_timeSyncTaskHandle, 1,&s_timeSyncTaskHandle, 0) != pdPASS) {
        s_timeSyncTaskHandle = nullptr;
        LOG_TIME_ERROR("create time sync task failed");
    }
}

// 请求停机（深睡前调）
void timeSyncRequestStop()
{
    s_stopRequested = true;
    LOG_TIME_INFO("time sync stop requested");
}

// 取本地时间
void timeSyncGetLocalTime(struct tm* out)
{
    if (out == nullptr) {return;}
    memset(out, 0, sizeof(*out));  // 清零out
    s_tryGetLocalTime(out);
}

// 取当前 RTC 时间
timeval getRtcTime()
{
    struct timeval now;
    gettimeofday(&now, nullptr);  // gettimeofday 读系统时间，按值返回 timeval
    return now;
}

// 查同步状态返回 s_state（IDLE/IN_PROGRESS/SUCCESS/FAILED）
TimeSyncState timeSyncGetState() {return s_state;}

// 深睡前的"时间存档"——记下睡前的时间和 RTC 计数器，为唤醒后恢复时间做准备
void timeSyncNoteSleepEntry()
{
    gettimeofday(&s_sleepEnterTime, nullptr);  // 记住"睡前几点"（存 RTC_DATA_ATTR，深睡不丢）
    s_sleepEnterRtcTime = rtc_time_get();  // 记住"睡前 RTC 计数器读数"

    // 确保 RTC 时钟源在深度睡眠期间保持运行（仅在使用外部晶振时）
    if constexpr (kUseExt32kCrystal) {
        rtc_clk_32k_enable(true);
        rtc_clk_slow_freq_set(RTC_SLOW_FREQ_32K_XTAL);
    }

    // 配置 RTC 域在深度睡眠期间保持供电
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
#if SOC_PM_SUPPORT_RTC_SLOW_MEM_PD
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_SLOW_MEM, ESP_PD_OPTION_ON);
#endif
#if SOC_PM_SUPPORT_RTC_FAST_MEM_PD
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_FAST_MEM, ESP_PD_OPTION_ON);
#endif

    LOG_TIME_DEBUG("Sleep enter - System time: %lld.%06ld, RTC ticks: %llu",
                   static_cast<long long>(s_sleepEnterTime.tv_sec),
                   static_cast<long>(s_sleepEnterTime.tv_usec),
                   static_cast<unsigned long long>(s_sleepEnterRtcTime));
}

// 唤醒后恢复时间——用"睡前存的快照 + RTC 走过的时长"算出当前准确时间
bool timeSyncRestoreFromWakeup() {
    if (s_sleepEnterRtcTime == 0) {  // 没存过（正常开机）→ 返回 false
        LOG_TIME_WARN("No RTC sleep data to restore");
        return false;
    }

    // 从深度睡眠唤醒，使用 RTC 计数器计算实际睡眠时长
    uint64_t wakeupRtcTime = rtc_time_get();  // 现在的 RTC 读数

    // RTC 刻度差值
    uint64_t rtcTicks = wakeupRtcTime - s_sleepEnterRtcTime;

    // RTC 慢时钟校准值（Q13.19 格式：1 个 RTC 周期等于多少微秒）。
    // esp_clk_slowclk_cal_get 按当前实际慢时钟源取校准值（晶振/内部 RC 通用）
    uint32_t calVal = esp_clk_slowclk_cal_get();  // 校准值（1 格 = 多少微秒）

    // 将 RTC 刻度转换为微秒：(ticks * cal_val) >> 19
    /*
    calVal 是什么：RTC 计数器不是标准时间单位（"格"），每格多少微秒因时钟源而异（晶振和 RC 的格子大小不同）。校准值就是"1 格 = ? 微秒"的换算系数。
    >> 19 是什么：校准值是 Q13.19 定点数（乘了 2¹⁹ 存储的）——右移 19 位就是除以 2¹⁹，还原真实值。这是嵌入式的定点数运算技巧（避免浮点、精度够用）。
    */
    uint64_t sleepDurationUs = (rtcTicks * static_cast<uint64_t>(calVal)) >> RTC_CLK_CAL_FRACT;

    LOG_TIME_DEBUG("RTC ticks on wakeup: %llu", static_cast<unsigned long long>(wakeupRtcTime));
    LOG_TIME_DEBUG("RTC ticks at sleep: %llu", static_cast<unsigned long long>(s_sleepEnterRtcTime));
    LOG_TIME_DEBUG("RTC ticks elapsed: %llu (cal_val=%lu)", static_cast<unsigned long long>(rtcTicks),
                   static_cast<unsigned long>(calVal));
    LOG_TIME_DEBUG("Actual sleep duration: %llu us (%.2f seconds)",
                   static_cast<unsigned long long>(sleepDurationUs), sleepDurationUs / 1000000.0);

    // 恢复系统时间：睡眠前时间 + 实际睡眠时长
    struct timeval correctedTime;
    correctedTime.tv_sec = s_sleepEnterTime.tv_sec + static_cast<time_t>(sleepDurationUs / 1000000);  // 整数秒
    correctedTime.tv_usec = s_sleepEnterTime.tv_usec + static_cast<suseconds_t>(sleepDurationUs % 1000000);  // 剩余的微秒

    // 处理微秒溢出（最多只会溢出一次）
    if (correctedTime.tv_usec >= 1000000) {
        correctedTime.tv_sec += 1;
        correctedTime.tv_usec -= 1000000;
    }

    settimeofday(&correctedTime, nullptr);  // 把修正后的时间写进系统时钟
    LOG_TIME_INFO("System time restored after sleep: %lld.%06ld s",
                  static_cast<long long>(correctedTime.tv_sec), static_cast<long>(correctedTime.tv_usec));

    struct timeval verifyTime;
    gettimeofday(&verifyTime, nullptr);  // 再读一次系统时钟
    LOG_TIME_DEBUG("Verified system time: %lld.%06ld s",
                   static_cast<long long>(verifyTime.tv_sec), static_cast<long>(verifyTime.tv_usec));
    return true;
}
