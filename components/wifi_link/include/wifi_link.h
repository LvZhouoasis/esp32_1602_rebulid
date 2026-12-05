#pragma once

#include <string>

// WIFI连接状态枚举类型
enum class WifiState {
    Idle,          // 空闲：未发起连接
    Connecting,    // 连接中
    Connected,     // 已连接（已获得 IP）
    Disconnected,  // 曾连接后断开（自动重连中）
    Failed         // 连接失败（多次尝试未成功）
};

// WIFI数据结构体，存放WiFi的id和密码
struct WifiCredentials {
    std::string ssid;
    std::string password;
};

// 初始化 WiFi 链路：esp_netif + esp_event loop + esp_wifi STA
bool wifiLinkInit();  

// 保存 WiFi 凭据到 NVS（namespace "wifi"，键 ssid/pass）
bool wifiLinkSaveCredentials(const std::string& ssid, const std::string& pass);

// 从 NVS 加载 WiFi 凭据
bool wifiLinkLoadCredentials(WifiCredentials& out);

// 清除 NVS 中的 WiFi 凭据
bool wifiLinkClearCredentials();

// 使用已存凭据后台连接 WiFi（非阻塞）
void wifiLinkConnectAsync();

// 查询是否已连接（已获得 IP）
bool wifiLinkIsConnected();

// 获取当前连接状态
WifiState wifiLinkGetState();

// 断开并停止 WiFi（深睡前经 PreSleep 钩子调用）
void wifiLinkStop();

// 设置 WiFi 省电模式（level 0=NONE 1=MIN_MODEM 2=MAX_MODEM）
void wifiLinkSetPowerSave(int level);

// 设置发射功率档位（lowPower true = 8.5dBm，false = 19.5dBm）
bool wifiLinkSetTxPowerLow(bool lowPower);

// 启动串口配网 CLI 任务
/*
命令：wifi set <SSID> <PASS> / wifi show / wifi clear / wifi connect / wifi status。
命令处理在独立 FreeRTOS 任务里fgets(stdin) 行读取
*/
void wifiLinkStartCli();