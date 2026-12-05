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
#include "lwip/netif.h"
#include "soc/rtc.h"

namespace {

// 外部 32.768kHz 晶振开关（焊上晶振后改 true，未焊保持 false）
// 强行开启不存在的晶振会让 RTC 停摆
constexpr bool kUseExt32kCrystal = false;

// 内部 NTP 同步与后台任务（不对外导出）
void initNtpTimeSync();
void timeSyncTask(void* parameter);
bool timeSyncRestoreFromWakeup();

// 时序参数
constexpr unsigned long kTimeSyncTimeoutMs = 30000;
constexpr unsigned long kTimeSyncRetryIntervalMs = 1000;
constexpr unsigned long kTimeSyncRetryAfterFailureMs = 15000;

// 入睡时刻 RTC 数据（RTC_DATA_ATTR 深睡保持）
RTC_DATA_ATTR struct timeval s_sleepEnterTime;
RTC_DATA_ATTR uint64_t s_sleepEnterRtcTime = 0;

std::atomic<TimeSyncState> s_state{TIME_SYNC_IDLE};
unsigned long s_syncStartTimeMs = 0;
unsigned long s_lastAttemptMs = 0;
unsigned long s_lastRetryAfterFailureMs = 0;
std::atomic<bool> s_stopRequested{false};
TaskHandle_t s_timeSyncTaskHandle = nullptr;

unsigned long s_nowMs() {
    return static_cast<unsigned long>(esp_timer_get_time() / 1000);
}

// 与网络层解耦：仅探测 lwIP netif 是否已获得 IP
bool s_isNetworkReady() {
    for (struct netif* n = netif_list; n != nullptr; n = n->next) {
        if (netif_is_up(n) && !ip4_addr_isany_val(*netif_ip4_addr(n))) {
            return true;
        }
    }
    return false;
}

// 时间同步有效性判定（时间已同步则回填 tm）
bool s_tryGetLocalTime(struct tm* out) {
    time_t now = 0;
    time(&now);
    if (now < 1609459200) {  // 2021-01-01 之前视为尚未同步
        return false;
    }
    localtime_r(&now, out);
    return out->tm_year > (2016 - 1900);
}

}  // namespace

void initTime(bool isSleepWakeup) {
    // 统一时区：设置 POSIX TZ 为 UTC+8
    setenv("TZ", "CST-8", 1);
    tzset();

    // 外部 32.768kHz 晶振（焊上后把 time_sync.cpp 的 kUseExt32kCrystal 改 true）。
    // 未焊晶振时硬切 32K_XTAL 会让 RTC 停摆，故默认保持内部 RC。
    if constexpr (kUseExt32kCrystal) {
        rtc_clk_32k_enable(true);
        vTaskDelay(pdMS_TO_TICKS(100));  // 等待晶振稳定
        rtc_clk_slow_freq_set(RTC_SLOW_FREQ_32K_XTAL);
    }

    // 确保 RTC 域在深度睡眠时保持供电（保持 RTC 时钟运行）
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
#if SOC_PM_SUPPORT_RTC_SLOW_MEM_PD
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_SLOW_MEM, ESP_PD_OPTION_ON);
#endif
#if SOC_PM_SUPPORT_RTC_FAST_MEM_PD
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_FAST_MEM, ESP_PD_OPTION_ON);
#endif

    if (isSleepWakeup && s_sleepEnterRtcTime > 0) {
        timeSyncRestoreFromWakeup();
    } else {
        struct timeval nowTv{};
        gettimeofday(&nowTv, nullptr);
        LOG_SYSTEM_DEBUG("Normal boot, system time: %lld.%06ld s",
                         static_cast<long long>(nowTv.tv_sec), static_cast<long>(nowTv.tv_usec));
    }

    rtc_slow_freq_t rtcSource = rtc_clk_slow_freq_get();
    if (rtcSource == RTC_SLOW_FREQ_32K_XTAL) {
        LOG_SYSTEM_DEBUG("RTC clock source: External 32.768 kHz crystal");
    } else if (rtcSource == RTC_SLOW_FREQ_RTC) {
        LOG_SYSTEM_DEBUG("RTC clock source: Internal 136 kHz RC oscillator");
    } else if (rtcSource == RTC_SLOW_FREQ_8MD256) {
        LOG_SYSTEM_DEBUG("RTC clock source: Internal 17.5 MHz RC oscillator divided by 256");
    } else {
        LOG_SYSTEM_DEBUG("RTC clock source: Internal RC oscillator");
    }

    uint64_t rtcTimeUs = static_cast<uint64_t>(esp_timer_get_time());
    LOG_SYSTEM_DEBUG("Current absolute time: %llu us", static_cast<unsigned long long>(rtcTimeUs));
}

namespace {

void initNtpTimeSync() {
    LOG_TIME_DEBUG("initNtpTimeSync called, checking network status...");

    if (!s_isNetworkReady()) {
        LOG_TIME_ERROR("Network not ready, cannot sync time");
        return;
    }

    LOG_TIME_DEBUG("Network ready, checking sync state...");

    if (s_state == TIME_SYNC_SUCCESS) {
        LOG_TIME_WARN("Time already synced");
        return;
    }

    if (s_state == TIME_SYNC_IN_PROGRESS) {
        LOG_TIME_WARN("Time sync already in progress");
        return;
    }

    LOG_TIME_INFO("Initializing time sync...");

    // 使用 lwIP 自带 SNTP（彻底去掉 WiFi.h / configTzTime）
    // 先 stop 保证幂等：失败退避重试时会再次进入本函数
    sntp_stop();
    sntp_setoperatingmode(SNTP_OPMODE_POLL);
    sntp_setservername(0, "ntp.aliyun.com");
#if SNTP_MAX_SERVERS > 1
    sntp_setservername(1, "ntp1.aliyun.com");
#endif
#if SNTP_MAX_SERVERS > 2
    sntp_setservername(2, "ntp.ntsc.ac.cn");
#endif
    sntp_init();

    s_state = TIME_SYNC_IN_PROGRESS;
    s_syncStartTimeMs = s_nowMs();
    s_lastAttemptMs = s_syncStartTimeMs;
    LOG_TIME_DEBUG("NTP servers configured, waiting for response...");
}

}  // namespace

void updateTimeSync() {
    // 仅在“进行中 + 网络已就绪”时更新，其他状态静默返回，避免高频噪音日志
    if (s_state != TIME_SYNC_IN_PROGRESS || !s_isNetworkReady()) {
        return;
    }

    const unsigned long now = s_nowMs();

    // 检查超时
    if (now - s_syncStartTimeMs > kTimeSyncTimeoutMs) {
        LOG_TIME_WARN("Sync timeout after %lu seconds", kTimeSyncTimeoutMs / 1000UL);
        s_state = TIME_SYNC_FAILED;
        s_lastRetryAfterFailureMs = now;
        return;
    }

    // 每秒尝试一次
    if (now - s_lastAttemptMs > kTimeSyncRetryIntervalMs) {
        s_lastAttemptMs = now;

        struct tm localTimeInfo;
        if (s_tryGetLocalTime(&localTimeInfo)) {
            LOG_TIME_INFO("NTP Time Synced successfully!");
            s_state = TIME_SYNC_SUCCESS;

            time_t unixTimestamp = time(nullptr);
            LOG_TIME_DEBUG("UNIX Timestamp (UTC): %lld", static_cast<long long>(unixTimestamp));

            LOG_TIME_DEBUG("Time sync took %lu ms", now - s_syncStartTimeMs);
            char timeStr[64];
            strftime(timeStr, sizeof(timeStr), "%Y-%m-%d %H:%M:%S", &localTimeInfo);
            LOG_TIME_INFO("Current time: %s", timeStr);
        } else {
            LOG_TIME_INFO("Waiting for NTP response...");
        }
    }
}

namespace {

void timeSyncTask(void* parameter) {
    LOG_TIME_DEBUG("Time sync background task started");

    // 若调用方传入 TaskHandle_t*，则在退出前清空，便于避免重复创建任务
    TaskHandle_t* handlePtr = static_cast<TaskHandle_t*>(parameter);

    // 等待网络完全就绪
    vTaskDelay(pdMS_TO_TICKS(500));
    LOG_TIME_DEBUG("Starting time sync loop...");

    while (!s_stopRequested) {
        const bool netReady = s_isNetworkReady();
        const unsigned long now = s_nowMs();

        if (!netReady) {
            // 掉线后恢复到空闲，等待重连后再发起同步
            if (s_state == TIME_SYNC_IN_PROGRESS || s_state == TIME_SYNC_FAILED) {
                s_state = TIME_SYNC_IDLE;
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        if (s_state == TIME_SYNC_SUCCESS) {
            // 已同步后低频巡检，降低后台开销
            vTaskDelay(pdMS_TO_TICKS(10000));
            continue;
        }

        if (s_state == TIME_SYNC_IDLE) {
            initNtpTimeSync();
        } else if (s_state == TIME_SYNC_IN_PROGRESS) {
            updateTimeSync();
        } else if (s_state == TIME_SYNC_FAILED) {
            // 失败后退避重试，保证“自动同步”可持续恢复
            if (now - s_lastRetryAfterFailureMs >= kTimeSyncRetryAfterFailureMs) {
                LOG_TIME_WARN("Retrying NTP sync after previous failure...");
                s_state = TIME_SYNC_IDLE;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    LOG_TIME_INFO("Time sync task exiting due to sleep request");

    if (handlePtr != nullptr) {
        *handlePtr = nullptr;
    }
    vTaskDelete(NULL);
}

}  // namespace

void ensureTimeSyncTaskRunning() {
    // 已请求停止（深睡前）则禁止重建：泵任务每帧会调到这里
    if (s_timeSyncTaskHandle != nullptr || s_stopRequested.load()) {
        return;
    }
    if (xTaskCreatePinnedToCore(timeSyncTask, "TimeSync", 4096, &s_timeSyncTaskHandle, 1,
                                &s_timeSyncTaskHandle, 0) != pdPASS) {
        s_timeSyncTaskHandle = nullptr;
        LOG_TIME_ERROR("create time sync task failed");
    }
}

void timeSyncRequestStop() {
    s_stopRequested = true;
    LOG_TIME_INFO("time sync stop requested");
}

void timeSyncGetLocalTime(struct tm* out) {
    if (out == nullptr) {
        return;
    }
    memset(out, 0, sizeof(*out));
    s_tryGetLocalTime(out);
}

timeval getRtcTime() {
    struct timeval now;
    gettimeofday(&now, nullptr);
    return now;
}

TimeSyncState timeSyncGetState() {
    return s_state;
}

void timeSyncNoteSleepEntry() {
    gettimeofday(&s_sleepEnterTime, nullptr);
    s_sleepEnterRtcTime = rtc_time_get();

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

namespace {

bool timeSyncRestoreFromWakeup() {
    if (s_sleepEnterRtcTime == 0) {
        LOG_TIME_WARN("No RTC sleep data to restore");
        return false;
    }

    // 从深度睡眠唤醒，使用 RTC 计数器计算实际睡眠时长
    uint64_t wakeupRtcTime = rtc_time_get();

    // RTC 刻度差值
    uint64_t rtcTicks = wakeupRtcTime - s_sleepEnterRtcTime;

    // RTC 慢时钟校准值（Q13.19 格式：1 个 RTC 周期等于多少微秒）。
    // esp_clk_slowclk_cal_get 按当前实际慢时钟源取校准值（晶振/内部 RC 通用）
    uint32_t calVal = esp_clk_slowclk_cal_get();

    // 将 RTC 刻度转换为微秒：(ticks * cal_val) >> 19
    uint64_t sleepDurationUs = (rtcTicks * static_cast<uint64_t>(calVal)) >> RTC_CLK_CAL_FRACT;

    LOG_TIME_DEBUG("RTC ticks on wakeup: %llu", static_cast<unsigned long long>(wakeupRtcTime));
    LOG_TIME_DEBUG("RTC ticks at sleep: %llu", static_cast<unsigned long long>(s_sleepEnterRtcTime));
    LOG_TIME_DEBUG("RTC ticks elapsed: %llu (cal_val=%lu)", static_cast<unsigned long long>(rtcTicks),
                   static_cast<unsigned long>(calVal));
    LOG_TIME_DEBUG("Actual sleep duration: %llu us (%.2f seconds)",
                   static_cast<unsigned long long>(sleepDurationUs), sleepDurationUs / 1000000.0);

    // 恢复系统时间：睡眠前时间 + 实际睡眠时长
    struct timeval correctedTime;
    correctedTime.tv_sec = s_sleepEnterTime.tv_sec + static_cast<time_t>(sleepDurationUs / 1000000);
    correctedTime.tv_usec = s_sleepEnterTime.tv_usec + static_cast<suseconds_t>(sleepDurationUs % 1000000);

    // 处理微秒溢出
    if (correctedTime.tv_usec >= 1000000) {
        correctedTime.tv_sec += 1;
        correctedTime.tv_usec -= 1000000;
    }

    settimeofday(&correctedTime, nullptr);
    LOG_TIME_INFO("System time restored after sleep: %lld.%06ld s",
                  static_cast<long long>(correctedTime.tv_sec), static_cast<long>(correctedTime.tv_usec));

    struct timeval verifyTime;
    gettimeofday(&verifyTime, nullptr);
    LOG_TIME_DEBUG("Verified system time: %lld.%06ld s",
                   static_cast<long long>(verifyTime.tv_sec), static_cast<long>(verifyTime.tv_usec));
    return true;
}

}  // namespace
