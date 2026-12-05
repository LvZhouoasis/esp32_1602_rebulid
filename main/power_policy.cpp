#include "power_policy.h"

#include "esp_pm.h"
#include "frame_buffer.h"
#include "logger.h"
#include "menu.h"
#include "tcp_stream.h"
#include "wifi_link.h"

namespace {

// 推流功耗配置常量
constexpr bool kStreamGlobalLowPower = true;      // STREAM_GLOBAL_LOW_POWER
constexpr bool kStreamConnectedLowTx = true;      // STREAM_CONNECTED_LOW_TX_POWER
constexpr int kStreamConnectedWifiPsLevel = 1;    // STREAM_CONNECTED_WIFI_PS_LEVEL (1=MIN_MODEM)
constexpr bool kAppInterfaceRfGateEnable = true;  // APP_INTERFACE_RF_GATE_ENABLE
constexpr uint32_t kStandbyAcceptPollMs = 500;    // STANDBY_ACCEPT_POLL_INTERVAL_MS 量级

enum class RuntimePowerMode : uint8_t { Standby = 0, ConnectedBalanced = 1, Performance = 2 };

esp_pm_lock_handle_t s_noLightSleepLock = nullptr;
esp_pm_lock_handle_t s_cpuFreqMaxLock = nullptr;
bool s_noLightSleepLockHeld = false;
bool s_cpuFreqMaxLockHeld = false;
RuntimePowerMode s_mode = RuntimePowerMode::Performance;
bool s_modeInitialized = false;

void setCpuMaxPerfMode(bool enabled)
{
    if (!s_cpuFreqMaxLock) return;
    if (enabled && !s_cpuFreqMaxLockHeld) {
        esp_pm_lock_acquire(s_cpuFreqMaxLock);
        s_cpuFreqMaxLockHeld = true;
    } else if (!enabled && s_cpuFreqMaxLockHeld) {
        esp_pm_lock_release(s_cpuFreqMaxLock);
        s_cpuFreqMaxLockHeld = false;
    }
}

void setLightSleepAllowed(bool allowed)
{
    if (!s_noLightSleepLock) return;
    if (allowed && s_noLightSleepLockHeld) {
        esp_pm_lock_release(s_noLightSleepLock);
        s_noLightSleepLockHeld = false;
    } else if (!allowed && s_noLightSleepLockHeld == false) {
        esp_pm_lock_acquire(s_noLightSleepLock);
        s_noLightSleepLockHeld = true;
    }
}

void applyMode(RuntimePowerMode mode)
{
    switch (mode) {
        case RuntimePowerMode::Standby:
            setCpuMaxPerfMode(false);
            setLightSleepAllowed(true);
            wifiLinkSetPowerSave(2);          // MAX_MODEM
            wifiLinkSetTxPowerLow(true);
            LOG_SYSTEM_INFO("Power -> STANDBY");
            break;
        case RuntimePowerMode::ConnectedBalanced:
            setLightSleepAllowed(false);
            setCpuMaxPerfMode(false);
            wifiLinkSetPowerSave(kStreamConnectedWifiPsLevel >= 2 ? 2 : 1);
            wifiLinkSetTxPowerLow(kStreamConnectedLowTx);
            LOG_SYSTEM_INFO("Power -> CONNECTED_BALANCED");
            break;
        case RuntimePowerMode::Performance:
        default:
            setLightSleepAllowed(false);
            wifiLinkSetPowerSave(0);          // NONE
            setCpuMaxPerfMode(true);
            wifiLinkSetTxPowerLow(false);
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

void powerPolicyTick()
{
    if (!s_modeInitialized) return;

    const bool clientConnected = tcpStreamIsClientConnected();
    const bool hasStreamWork = clientConnected || frameBufferPending() > 0;
    const bool inMenu = menuIsInMenuMode();
    // 注意菜单语义：进入应用后 inMenuMode 仍为 true，只有推流屏会置 false。
    // 因此“非推流应用中”要用 isInSubInterface() 判定（避免 RF 闸门失效）
    const bool inWirelessScreen = menuIsWirelessScreenActive();
    const bool inNonWirelessApp = isInSubInterface() && !inWirelessScreen;
    const bool appNeedsNet = inNonWirelessApp && isAppInterfaceNetworkRequired();
    const bool appGateActive = kAppInterfaceRfGateEnable && inNonWirelessApp && !appNeedsNet;
    const bool lowActivityIdle = inMenu && !hasStreamWork && wifiLinkIsConnected();

    RuntimePowerMode desired = RuntimePowerMode::Performance;
    if (appGateActive || lowActivityIdle) desired = RuntimePowerMode::Standby;
    else if ((kStreamGlobalLowPower && clientConnected) || appNeedsNet) desired = RuntimePowerMode::ConnectedBalanced;

    if (desired != s_mode) {
        s_mode = desired;
        applyMode(s_mode);
    }

    // TCP 服务跟随 WiFi + 应用网关起停
    if (wifiLinkIsConnected()) {
        if (appGateActive || inNonWirelessApp) {
            tcpStreamStop();
            // 服务停了才允许 MAX_MODEM 省电（wifiLink 内部只在变更时下指令）
            wifiLinkSetPowerSave(2);
            wifiLinkSetTxPowerLow(true);
        } else {
            if (!tcpStreamIsClientConnected()) {
                tcpStreamStart();  // 幂等：已在监听则直接返回 true
            }
            if (s_mode == RuntimePowerMode::Standby) {
                wifiLinkSetPowerSave(0);  // 服务在听：RX 不省电以保可被连接
            }
        }
    }
}

uint32_t powerPolicyAcceptIntervalMs()
{
    const bool inMenu = menuIsInMenuMode();
    const bool hasStreamWork = tcpStreamIsClientConnected() || frameBufferPending() > 0;
    const bool lowActivityIdle = inMenu && !hasStreamWork && wifiLinkIsConnected();
    return lowActivityIdle ? kStandbyAcceptPollMs : 120;
}
