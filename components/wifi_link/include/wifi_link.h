#pragma once

/**
 * @file wifi_link.h
 * @brief WiFi 管理 + 串口配网组件（ESP-IDF）
 *
 * 提供 STA 连接状态机（Idle→Connecting→Connected/Failed）、NVS 凭据
 * 持久化、异步连接与断线自动重连、串口 CLI 配网。
 * 凭据存于 NVS（namespace "wifi"，键 "ssid"/"pass"）
 * 的 /wifi_config.txt。
 */

#include <string>

/**
 * @brief WiFi 连接状态（五态）
 */
enum class WifiState {
    Idle,          /**< 空闲：未发起连接 */
    Connecting,    /**< 连接中 */
    Connected,     /**< 已连接（已获得 IP） */
    Disconnected,  /**< 曾连接后断开（自动重连中） */
    Failed         /**< 连接失败（多次尝试未成功） */
};

/**
 * @brief WiFi 凭据
 */
struct WifiCredentials {
    std::string ssid;
    std::string password;
};

/**
 * @brief 初始化 WiFi 链路：esp_netif + esp_event loop + esp_wifi STA
 * @return true = 初始化成功
 * @details 从 NVS 加载凭据；已存则自动后台连接。可在 wifiLinkStop()
 *          后重复调用（幂等清理后重建）。
 */
bool wifiLinkInit();

/**
 * @brief 保存 WiFi 凭据到 NVS（namespace "wifi"，键 ssid/pass）
 * @param ssid SSID
 * @param pass 密码
 * @return true = 保存成功
 */
bool wifiLinkSaveCredentials(const std::string& ssid, const std::string& pass);

/**
 * @brief 从 NVS 加载 WiFi 凭据
 * @param[out] out 加载到的凭据（同时缓存为当前凭据）
 * @return true = 加载成功且 SSID 非空
 */
bool wifiLinkLoadCredentials(WifiCredentials& out);

/**
 * @brief 清除 NVS 中的 WiFi 凭据
 * @return true = 清除成功（或本就无凭据）
 */
bool wifiLinkClearCredentials();

/**
 * @brief 使用已存凭据后台连接 WiFi（非阻塞）
 * @details 未初始化时会自动先做 wifiLinkInit()。
 */
void wifiLinkConnectAsync();

/**
 * @brief 查询是否已连接（已获得 IP）
 */
bool wifiLinkIsConnected();

/**
 * @brief 获取当前连接状态
 */
WifiState wifiLinkGetState();

/**
 * @brief 断开并停止 WiFi（深睡前经 PreSleep 钩子调用）
 * @details 只做断开/停 WiFi/驱动反初始化，不依赖 sleep_manager。
 *          之后可再次 wifiLinkInit() / wifiLinkConnectAsync()。
 */
void wifiLinkStop();

/**
 * @brief 设置 WiFi 省电模式
 * @param level 0=NONE 1=MIN_MODEM 2=MAX_MODEM
 */
void wifiLinkSetPowerSave(int level);

/**
 * @brief 设置发射功率档位
 * @param lowPower true = 8.5dBm，false = 19.5dBm
 * @return true = 设置成功
 */
bool wifiLinkSetTxPowerLow(bool lowPower);

/**
 * @brief 启动串口配网 CLI 任务
 * @details 命令：wifi set <SSID> <PASS> / wifi show / wifi clear /
 *          wifi connect / wifi status。命令处理在独立 FreeRTOS 任务里
 *          fgets(stdin) 行读取。
 */
void wifiLinkStartCli();
