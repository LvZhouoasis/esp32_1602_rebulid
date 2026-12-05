#include "power_policy.h"

#include "esp_pm.h"
#include "frame_buffer.h"
#include "logger.h"
#include "menu.h"
#include "tcp_stream.h"
#include "wifi_link.h"

namespace {

// 推流时全局低功耗开关（有 TCP 客户端连着推流时，是否启用省电措施）
constexpr bool kStreamGlobalLowPower = true;
// 有连接时降低发射功率（WiFi 有客户端连接时，把射频发射功率调低）
constexpr bool kStreamConnectedLowTx = true;
// 有连接时 WiFi 省电级别（0=NONE, 1=MIN_MODEM, 2=MAX_MODEM）
constexpr int kStreamConnectedWifiPsLevel = 1;
// 本地应用的射频闸门开关（进入不需要网络的本地应用（比如时钟、番茄钟）时，是否直接关掉 WiFi 射频（TCP 停服 + MAX_MODEM 省电 + 低发射功率））
constexpr bool kAppInterfaceRfGateEnable = true;
// 待机时 TCP accept 的轮询间隔
constexpr uint32_t kStandbyAcceptPollMs = 500;

// 强类型枚举，当前功耗档位
enum class RuntimePowerMode : uint8_t { 
    Standby = 0, 
    ConnectedBalanced = 1,
    Performance = 2 
};

// ESP-IDF 电源管理锁的句柄（"禁止 light sleep 的锁"）
esp_pm_lock_handle_t s_noLightSleepLock = nullptr;
// ESP-IDF 电源管理锁的句柄（"CPU 频率最大模式锁"）锁住是CPU不降频
esp_pm_lock_handle_t s_cpuFreqMaxLock = nullptr;
bool s_noLightSleepLockHeld = false;   // 记录"禁止 light sleep 的锁"当前是否被持有
bool s_cpuFreqMaxLockHeld = false;     // 记录"锁 CPU 最高频的锁"是否被持有
// 当前功耗档位
RuntimePowerMode s_mode = RuntimePowerMode::Performance;
bool s_modeInitialized = false;  // 记录是否已初始化功耗档位

// 控制 CPU 是否锁定在最高频率
void setCpuMaxPerfMode(bool enabled)
{
    if (!s_cpuFreqMaxLock) return;  // 如果没有创建锁，直接返回
    // 想锁最高频 且 当前还没锁着
    if (enabled && !s_cpuFreqMaxLockHeld) {
        esp_pm_lock_acquire(s_cpuFreqMaxLock);  // 加锁
        s_cpuFreqMaxLockHeld = true;            // 记录状态
    }
    // 想解锁最高频 且 当前有锁着
    else if (!enabled && s_cpuFreqMaxLockHeld) {
        esp_pm_lock_release(s_cpuFreqMaxLock);  // 解锁
        s_cpuFreqMaxLockHeld = false;          // 记录状态
    }
}

// 控制是否允许进入light sleep
void setLightSleepAllowed(bool allowed)
{
    if (!s_noLightSleepLock) return;  // 锁句柄为空就返回
    // 想允许 light sleep 且 当前有锁着
    if (allowed && s_noLightSleepLockHeld) {
        esp_pm_lock_release(s_noLightSleepLock);  // 解锁
        s_noLightSleepLockHeld = false;
    }
    // 想禁止 light sleep 且 当前没有锁着
    else if (!allowed && s_noLightSleepLockHeld == false) {
        esp_pm_lock_acquire(s_noLightSleepLock);  // 加锁
        s_noLightSleepLockHeld = true;
    }
}

// 应用功耗档位
void applyMode(RuntimePowerMode mode)
{
    switch (mode) {
        // 待机——最省电
        case RuntimePowerMode::Standby:
            setCpuMaxPerfMode(false);    // 允许 CPU 降频到 80MHz
            setLightSleepAllowed(true);  // 允许 light sleep
            wifiLinkSetPowerSave(2);          // MAX_MODEM
            wifiLinkSetTxPowerLow(true);     // 低发射功率
            LOG_SYSTEM_INFO("Power -> STANDBY");
            break;
        // 有连接——平衡模式
        case RuntimePowerMode::ConnectedBalanced:
            setLightSleepAllowed(false);   // 禁止 light sleep（睡了可能收不到数据）
            setCpuMaxPerfMode(false);      // 允许 CPU 降频到 80MHz
            wifiLinkSetPowerSave(kStreamConnectedWifiPsLevel >= 2 ? 2 : 1);  // MIN_MODEM
            wifiLinkSetTxPowerLow(kStreamConnectedLowTx);  // 低发射功率
            LOG_SYSTEM_INFO("Power -> CONNECTED_BALANCED");
            break;
        // 满性能——不省电
        case RuntimePowerMode::Performance:
        default:
            setLightSleepAllowed(false);      // 禁止 light sleep。高性能场景不能睡
            wifiLinkSetPowerSave(0);          // NONE
            setCpuMaxPerfMode(true);          // 锁住最高频
            wifiLinkSetTxPowerLow(false);     // 发射功率恢复正常
            LOG_SYSTEM_INFO("Power -> PERFORMANCE");
            break;
    }
}

} // namespace

void powerPolicyInit()
{
    esp_pm_config_t pmConfig = {};
    pmConfig.max_freq_mhz = 240;
    pmConfig.min_freq_mhz = 80;
    pmConfig.light_sleep_enable = true;
    esp_pm_configure(&pmConfig);
    LOG_SYSTEM_INFO("PM configured: light sleep ENABLED, max=240MHz, min=80MHz");

    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "nols", &s_noLightSleepLock);
    if (s_noLightSleepLock) {
        esp_pm_lock_acquire(s_noLightSleepLock);
        s_noLightSleepLockHeld = true;
    }
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "cpumax", &s_cpuFreqMaxLock);
    if (s_cpuFreqMaxLock) {
        esp_pm_lock_acquire(s_cpuFreqMaxLock);
        s_cpuFreqMaxLockHeld = true;
    }
    s_mode = RuntimePowerMode::Performance;
    s_modeInitialized = true;
}

// 核心函数
void powerPolicyTick()
{
    if (!s_modeInitialized) return;  // 没初始化直接返回

    // TCP 客户端是否已连接（有人在推流）
    const bool clientConnected = tcpStreamIsClientConnected();
    // 有没有推流工作要做：有人连着 或 帧缓冲区还有数据没发出去
    const bool hasStreamWork = clientConnected || frameBufferPending() > 0;
    // 是否在菜单模式（进入应用后这个值仍然是 true，只有推流界面才设为 false）
    const bool inMenu = menuIsInMenuMode();
    // 是否在推流界面（无线投屏界面）
    const bool inWirelessScreen = menuIsWirelessScreenActive();
    // 是否在纯本地应用里（时钟、番茄钟、设置等） 且 不是推流界面
    const bool inNonWirelessApp = isInSubInterface() && !inWirelessScreen;
    // 当前本地应用是否需要网络
    const bool appNeedsNet = inNonWirelessApp && isAppInterfaceNetworkRequired();
    // 配置允许闸门（kAppInterfaceRfGateEnable=true） 且 在本地应用里 且 这个应用不需要网络 则 可以关射频省电
    const bool appGateActive = kAppInterfaceRfGateEnable && inNonWirelessApp && !appNeedsNet;
    // 低活动空闲：在菜单 且 不在子界面（应用） 且 没有推流任务 且 WiFi 已连接。说明"一切就绪但没事干"，可以进待机
    const bool lowActivityIdle = inMenu && !isInSubInterface() && !hasStreamWork && wifiLinkIsConnected();

    // 评估当前功耗档位
    RuntimePowerMode desired = RuntimePowerMode::Performance;  // 默认性能档
    // 射频闸门生效 或 低活动空闲 → Standby（最省电）
    if (appGateActive || lowActivityIdle) desired = RuntimePowerMode::Standby;
    // 其他情况：ConnectedBalanced（有连接省电）
    else if ((kStreamGlobalLowPower && clientConnected) || appNeedsNet) desired = RuntimePowerMode::ConnectedBalanced;

    if (desired != s_mode) {  // 发现变更
        s_mode = desired;     // 更新当前档位
        applyMode(s_mode);     // 应用新档位
    }

    // WiFi 连上了才管 TCP 服务
    if (wifiLinkIsConnected()) {
        // 在本地应用里（不需要网络）→ 关 TCP
        if (appGateActive || inNonWirelessApp) {
            tcpStreamStop();
            // 服务停了才允许 MAX_MODEM 省电（wifiLink 内部只在变更时下指令）
            wifiLinkSetPowerSave(2);
            wifiLinkSetTxPowerLow(true);
        }
        // 不在本地应用里（在菜单或推流界面）→ 保持 TCP 可用
        else {
            // 如果没有客户端连着，确保 TCP 服务在监听
            if (!tcpStreamIsClientConnected()) {tcpStreamStart();}  // 幂等：已在监听则直接返回 true
            // 如果在待机档，确保 RX 不省电以保可被连接
            if (s_mode == RuntimePowerMode::Standby) {wifiLinkSetPowerSave(0);}  // 服务在听：RX 不省电以保可被连接
        }
    }
}

// 返回 TCP accept 的轮询间隔（毫秒）
uint32_t powerPolicyAcceptIntervalMs()
{
    const bool inMenu = menuIsInMenuMode();  // 是否在菜单模式
    // 有没有推流工作
    const bool hasStreamWork = tcpStreamIsClientConnected() || frameBufferPending() > 0;
    // 低活动空闲：不在推流界面 且 不在子界面 且 没活干 且 有网
    const bool lowActivityIdle = inMenu && !isInSubInterface() && !hasStreamWork && wifiLinkIsConnected();
    // 空闲 → 返回 500ms（kStandbyAcceptPollMs） 不空闲 → 返回 120ms
    return lowActivityIdle ? kStandbyAcceptPollMs : 120;
}
