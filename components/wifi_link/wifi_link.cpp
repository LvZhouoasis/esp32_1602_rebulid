/**
 * @file wifi_link.cpp
 * @brief WiFi 管理 + 串口配网实现（ESP-IDF）
 *
 * - 凭据持久化：NVS namespace "wifi"，键 "ssid"/"pass"
 * - 状态机：Idle→Connecting→Connected/Failed，断线自动重连（指数退避）
 * - CLI：独立 FreeRTOS 任务 fgets(stdin) 行读取
 * - 事件回调只做状态机与转发，不做耗时工作
 */
#include "wifi_link.h"

#include "logger.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace {

constexpr const char* kNvsNamespace = "wifi";
constexpr const char* kKeySsid = "ssid";
constexpr const char* kKeyPass = "pass";

constexpr int kMaxConnectAttempts = 5;
constexpr uint32_t kBackoffBaseMs = 2000;
constexpr uint32_t kBackoffMaxMs = 30000;

std::atomic<WifiState> s_state{WifiState::Idle};
WifiCredentials s_creds;
// 凭据缓存跨任务读写（CLI 任务写、菜单/连接任务读），必须互斥
std::mutex s_credsMutex;
// 省电/发射功率已应用值缓存：功耗策略每帧调用，只在变更时真正下指令
std::atomic<int> s_appliedPsLevel{-1};
std::atomic<int> s_appliedTxLow{-1};

std::atomic<bool> s_initialized{false};
std::atomic<bool> s_wifiInited{false};
std::atomic<bool> s_wifiStarted{false};
std::atomic<bool> s_stopInProgress{false};
std::atomic<bool> s_everConnected{false};
std::atomic<int> s_connectAttempts{0};

bool s_netifStackInited = false;
bool s_handlersRegistered = false;
esp_netif_t* s_staNetif = nullptr;
esp_event_handler_instance_t s_wifiEventInst = nullptr;
esp_event_handler_instance_t s_ipEventInst = nullptr;
esp_timer_handle_t s_reconnectTimer = nullptr;
TaskHandle_t s_cliTaskHandle = nullptr;

// ---------------------------------------------------------------------------
// NVS
// ---------------------------------------------------------------------------

bool ensureNvsReady()
{
    nvs_handle_t probe;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &probe);
    if (err == ESP_OK) {
        nvs_close(probe);
        return true;
    }
    if (err != ESP_ERR_NVS_NOT_INITIALIZED) {
        LOG_WIFI_ERROR("nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        LOG_WIFI_WARN("NVS partition unusable (%s), erasing...", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("NVS init failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool nvsGetStr(nvs_handle_t handle, const char* key, std::string& value)
{
    size_t len = 0;
    esp_err_t err = nvs_get_str(handle, key, nullptr, &len);
    if (err != ESP_OK || len == 0) return false;
    std::string buf(len, '\0');
    err = nvs_get_str(handle, key, buf.data(), &len);
    if (err != ESP_OK) return false;
    if (len > 0) buf.resize(len - 1);  // len 含结尾 NUL
    value = buf;
    return true;
}

// ---------------------------------------------------------------------------
// 连接辅助
// ---------------------------------------------------------------------------

bool applyStaConfig()
{
    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    {
        std::lock_guard<std::mutex> lock(s_credsMutex);
        size_t n = s_creds.ssid.size();
        if (n >= sizeof(wc.sta.ssid)) n = sizeof(wc.sta.ssid) - 1;
        memcpy(wc.sta.ssid, s_creds.ssid.c_str(), n);
        n = s_creds.password.size();
        if (n >= sizeof(wc.sta.password)) n = sizeof(wc.sta.password) - 1;
        memcpy(wc.sta.password, s_creds.password.c_str(), n);
    }
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("esp_wifi_set_config failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

void scheduleReconnect()
{
    if (s_reconnectTimer == nullptr) return;
    int shift = s_connectAttempts.load() - 1;
    if (shift < 0) shift = 0;
    if (shift > 4) shift = 4;
    uint32_t delayMs = kBackoffBaseMs << shift;
    if (delayMs > kBackoffMaxMs) delayMs = kBackoffMaxMs;
    esp_timer_stop(s_reconnectTimer);  // 未启动时返回错误，忽略
    esp_err_t err = esp_timer_start_once(s_reconnectTimer, static_cast<uint64_t>(delayMs) * 1000ULL);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("reconnect timer start failed: %s", esp_err_to_name(err));
    }
}

void reconnectTimerCb(void*)
{
    if (!s_initialized.load() || s_stopInProgress.load()) return;
    WifiState st = s_state.load();
    if (st == WifiState::Connecting || st == WifiState::Disconnected) {
        LOG_WIFI_INFO("WiFi reconnecting (attempt %d)...", s_connectAttempts.load() + 1);
        s_state.store(WifiState::Connecting);
        esp_wifi_connect();
    }
}

void handleDisconnected(int reason)
{
    if (!s_initialized.load() || s_stopInProgress.load()) {
        s_state.store(WifiState::Idle);
        return;
    }
    WifiState st = s_state.load();
    s_connectAttempts.fetch_add(1);
    if (st == WifiState::Connected) {
        s_state.store(WifiState::Disconnected);
        LOG_WIFI_WARN("WiFi disconnected (reason=%d), auto-reconnect", reason);
        scheduleReconnect();
    } else if (st == WifiState::Connecting || st == WifiState::Disconnected) {
        if (s_everConnected.load()) {
            s_state.store(WifiState::Disconnected);
            LOG_WIFI_WARN("WiFi reconnect failed (reason=%d), attempt=%d",
                          reason, s_connectAttempts.load());
            scheduleReconnect();
        } else if (s_connectAttempts.load() >= kMaxConnectAttempts) {
            s_state.store(WifiState::Failed);
            LOG_WIFI_ERROR("WiFi connect failed after %d attempts (reason=%d)",
                           s_connectAttempts.load(), reason);
        } else {
            s_state.store(WifiState::Connecting);
            LOG_WIFI_WARN("WiFi connect attempt %d failed (reason=%d), retrying",
                          s_connectAttempts.load(), reason);
            scheduleReconnect();
        }
    }
}

void wifiEventHandler(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
            case WIFI_EVENT_STA_START:
                s_wifiStarted.store(true);
                if (s_state.load() == WifiState::Connecting) {
                    esp_wifi_connect();
                }
                break;
            case WIFI_EVENT_STA_STOP:
                s_wifiStarted.store(false);
                break;
            case WIFI_EVENT_STA_DISCONNECTED: {
                int reason = -1;
                if (data != nullptr) {
                    reason = static_cast<int>(
                        static_cast<const wifi_event_sta_disconnected_t*>(data)->reason);
                }
                handleDisconnected(reason);
                break;
            }
            default:
                break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_state.store(WifiState::Connected);
        s_everConnected.store(true);
        s_connectAttempts.store(0);
        if (s_reconnectTimer != nullptr) {
            esp_timer_stop(s_reconnectTimer);
        }
        const ip_event_got_ip_t* got = static_cast<const ip_event_got_ip_t*>(data);
        if (got != nullptr) {
            LOG_WIFI_INFO("WiFi connected, IP: " IPSTR, IP2STR(&got->ip_info.ip));
        } else {
            LOG_WIFI_INFO("WiFi connected");
        }
    }
}

void formatCurrentIp(char* buf, size_t bufLen)
{
    if (s_staNetif != nullptr) {
        esp_netif_ip_info_t info;
        if (esp_netif_get_ip_info(s_staNetif, &info) == ESP_OK) {
            snprintf(buf, bufLen, IPSTR, IP2STR(&info.ip));
            return;
        }
    }
    snprintf(buf, bufLen, "0.0.0.0");
}

void trimInPlace(std::string& s)
{
    const char* kWs = " \t\r\n";
    // 中文输入法常打出全角空格（UTF-8: E3 80 80），统一归一成 ASCII 空格再修剪
    size_t pos = 0;
    while ((pos = s.find("\xE3\x80\x80", pos)) != std::string::npos) {
        s.replace(pos, 3, " ");
        ++pos;
    }
    size_t b = s.find_first_not_of(kWs);
    if (b == std::string::npos) {
        s.clear();
        return;
    }
    size_t e = s.find_last_not_of(kWs);
    s = s.substr(b, e - b + 1);
}

// ---------------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------------

void handleCliLine(std::string line)
{
    trimInPlace(line);
    if (line.empty()) return;

    // 回显收到的行：串口监视器不回显，没有这行用户不知道命令有没有进去
    printf("> %s\n", line.c_str());

    const std::string kSetPrefix = "wifi set ";
    if (line.rfind(kSetPrefix, 0) == 0) {
        std::string rest = line.substr(kSetPrefix.size());
        std::string ssid;
        std::string pass;
        if (!rest.empty() && rest[0] == '"') {
            // 引号形式：wifi set "带空格的名字" 密码
            size_t close = rest.find('"', 1);
            if (close != std::string::npos && close > 1) {
                ssid = rest.substr(1, close - 1);
                pass = rest.substr(close + 1);
                trimInPlace(pass);
            }
        } else {
            // 无引号形式：最后一个空格切分——空格全归 SSID，末段归密码
            // （支持 wifi set REDMI Turbo 4 18128260809）
            size_t lastSp = rest.rfind(' ');
            if (lastSp != std::string::npos && lastSp > 0) {
                ssid = rest.substr(0, lastSp);
                pass = rest.substr(lastSp + 1);
            }
        }
        if (!ssid.empty()) {
            wifiLinkSaveCredentials(ssid, pass);
            printf("OK: saved SSID=%s\n", ssid.c_str());
            wifiLinkConnectAsync();  // 保存即发起连接，省一步 wifi connect
            printf("OK: connecting...\n");
        } else {
            printf("Usage: wifi set <SSID> <PASSWORD>\n");
            printf("  SSID with spaces: wifi set \"My WiFi Name\" <PASSWORD>\n");
        }
    } else if (line == "wifi show") {
        std::lock_guard<std::mutex> lock(s_credsMutex);
        printf("SSID: %s\nPASSWORD: %s\n", s_creds.ssid.c_str(), s_creds.password.c_str());
    } else if (line == "wifi clear") {
        wifiLinkClearCredentials();
        printf("OK: config cleared\n");
    } else if (line == "wifi connect") {
        wifiLinkConnectAsync();
        printf("OK: connecting...\n");
    } else if (line == "wifi status") {
        const char* status = wifiLinkIsConnected() ? "CONNECTED" : "DISCONNECTED";
        char ipBuf[16];
        formatCurrentIp(ipBuf, sizeof(ipBuf));
        printf("Status: %s, IP: %s\n", status, ipBuf);
    } else {
        printf("Unknown command: '%s'\n", line.c_str());
        printf("Commands: wifi set/show/clear/connect/status\n");
    }
    fflush(stdout);
}

void cliTask(void*)
{
    char buf[160];
    for (;;) {
        if (fgets(buf, static_cast<int>(sizeof(buf)), stdin) == nullptr) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        std::string line(buf);
        handleCliLine(line);
    }
}

bool wifiEnsureNetifAndEventLoop()
{
    if (!s_netifStackInited) {
        esp_err_t err = esp_netif_init();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            LOG_WIFI_ERROR("esp_netif_init failed: %s", esp_err_to_name(err));
            return false;
        }
        s_netifStackInited = true;
    }

    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        LOG_WIFI_ERROR("esp_event_loop_create_default failed: %s", esp_err_to_name(err));
        return false;
    }

    if (s_staNetif == nullptr) {
        s_staNetif = esp_netif_create_default_wifi_sta();
        if (s_staNetif == nullptr) {
            LOG_WIFI_ERROR("esp_netif_create_default_wifi_sta failed");
            return false;
        }
    }
    return true;
}

bool wifiEnsureDriverAndEventHandlers()
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("esp_wifi_init failed: %s", esp_err_to_name(err));
        return false;
    }
    s_wifiInited.store(true);

    if (!s_handlersRegistered) {
        err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  &wifiEventHandler, nullptr,
                                                  &s_wifiEventInst);
        if (err != ESP_OK) {
            LOG_WIFI_ERROR("WIFI_EVENT handler register failed: %s", esp_err_to_name(err));
            return false;
        }
        err = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID,
                                                  &wifiEventHandler, nullptr,
                                                  &s_ipEventInst);
        if (err != ESP_OK) {
            LOG_WIFI_ERROR("IP_EVENT handler register failed: %s", esp_err_to_name(err));
            return false;
        }
        s_handlersRegistered = true;
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("esp_wifi_set_mode failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool wifiEnsureReconnectTimer()
{
    if (s_reconnectTimer == nullptr) {
        esp_timer_create_args_t timerArgs = {};
        timerArgs.callback = &reconnectTimerCb;
        timerArgs.arg = nullptr;
        timerArgs.dispatch_method = ESP_TIMER_TASK;
        timerArgs.name = "wifi_reconnect";
        esp_err_t err = esp_timer_create(&timerArgs, &s_reconnectTimer);
        if (err != ESP_OK) {
            LOG_WIFI_ERROR("esp_timer_create failed: %s", esp_err_to_name(err));
            s_initialized.store(false);
            return false;
        }
    }
    return true;
}

void wifiAutoConnectIfConfigured()
{
    WifiCredentials creds;
    if (wifiLinkLoadCredentials(creds)) {
        wifiLinkConnectAsync();
    } else {
        LOG_WIFI_WARN("No WiFi config. Use serial: wifi set <SSID> <PASSWORD>");
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// 公共 API
// ---------------------------------------------------------------------------

bool wifiLinkInit()
{
    if (s_initialized.load()) return true;

    if (!ensureNvsReady()) return false;

    if (!wifiEnsureNetifAndEventLoop()) return false;

    if (!wifiEnsureDriverAndEventHandlers()) return false;

    s_connectAttempts.store(0);
    s_everConnected.store(false);
    s_state.store(WifiState::Idle);
    s_initialized.store(true);

    if (!wifiEnsureReconnectTimer()) return false;

    LOG_WIFI_INFO("WiFi link initialized");

    wifiAutoConnectIfConfigured();
    return true;
}

bool wifiLinkSaveCredentials(const std::string& ssid, const std::string& pass)
{
    if (ssid.empty()) {
        LOG_WIFI_WARN("Save failed: empty SSID");
        return false;
    }
    if (!ensureNvsReady()) return false;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_set_str(handle, kKeySsid, ssid.c_str());
    if (err == ESP_OK) err = nvs_set_str(handle, kKeyPass, pass.c_str());
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("Save WiFi credentials failed: %s", esp_err_to_name(err));
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(s_credsMutex);
        s_creds.ssid = ssid;
        s_creds.password = pass;
    }
    LOG_WIFI_INFO("WiFi config saved: SSID=%s", ssid.c_str());
    return true;
}

bool wifiLinkLoadCredentials(WifiCredentials& out)
{
    if (!ensureNvsReady()) return false;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        LOG_WIFI_WARN("No WiFi config found");
        return false;
    }
    std::string ssid;
    std::string pass;
    bool ok = nvsGetStr(handle, kKeySsid, ssid);
    if (ok) nvsGetStr(handle, kKeyPass, pass);  // 密码允许为空（开放网络）
    nvs_close(handle);
    if (!ok || ssid.empty()) {
        LOG_WIFI_WARN("No WiFi config found");
        return false;
    }
    out.ssid = ssid;
    out.password = pass;
    {
        std::lock_guard<std::mutex> lock(s_credsMutex);
        s_creds = out;
    }
    LOG_WIFI_INFO("WiFi config loaded: SSID=%s", ssid.c_str());
    return true;
}

bool wifiLinkClearCredentials()
{
    if (!ensureNvsReady()) return false;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }
    nvs_erase_key(handle, kKeySsid);  // 不存在时忽略
    nvs_erase_key(handle, kKeyPass);
    err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("Clear WiFi credentials failed: %s", esp_err_to_name(err));
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(s_credsMutex);
        s_creds.ssid.clear();
        s_creds.password.clear();
    }
    LOG_WIFI_INFO("WiFi config cleared");
    return true;
}

void wifiLinkConnectAsync()
{
    if (!s_initialized.load()) {
        LOG_WIFI_WARN("wifi link not initialized, initializing first...");
        if (!wifiLinkInit()) return;
        return;  // Init 内已有凭据会自动连接
    }
    std::string ssidSnapshot;
    {
        std::lock_guard<std::mutex> lock(s_credsMutex);
        ssidSnapshot = s_creds.ssid;
    }
    if (ssidSnapshot.empty()) {
        LOG_WIFI_WARN("No WiFi credentials, use: wifi set <SSID> <PASSWORD>");
        return;
    }
    WifiState st = s_state.load();
    if (st == WifiState::Connected) {
        LOG_WIFI_INFO("WiFi already connected");
        return;
    }
    if (st == WifiState::Connecting) {
        LOG_WIFI_INFO("WiFi already connecting");
        return;
    }
    s_connectAttempts.store(0);
    if (s_reconnectTimer != nullptr) {
        esp_timer_stop(s_reconnectTimer);
    }
    if (!applyStaConfig()) return;
    s_state.store(WifiState::Connecting);
    LOG_WIFI_INFO("Connecting to WiFi: %s ...", ssidSnapshot.c_str());
    if (s_wifiStarted.load()) {
        esp_wifi_connect();
    } else {
        esp_wifi_start();  // STA_START 事件里发起 connect
    }
}

bool wifiLinkIsConnected()
{
    return s_state.load() == WifiState::Connected;
}

WifiState wifiLinkGetState()
{
    return s_state.load();
}

void wifiLinkStop()
{
    if (!s_initialized.load() && !s_wifiInited.load()) return;

    s_stopInProgress.store(true);
    if (s_reconnectTimer != nullptr) {
        esp_timer_stop(s_reconnectTimer);
    }
    if (s_wifiInited.load()) {
        esp_wifi_disconnect();
        if (s_wifiStarted.load()) {
            esp_wifi_stop();
            s_wifiStarted.store(false);
        }
        esp_wifi_deinit();
        s_wifiInited.store(false);
    }
    s_initialized.store(false);
    s_everConnected.store(false);
    s_connectAttempts.store(0);
    s_state.store(WifiState::Idle);
    s_stopInProgress.store(false);
    s_appliedPsLevel.store(-1);   // 重启后硬件回到默认，缓存失效
    s_appliedTxLow.store(-1);
    LOG_WIFI_INFO("WiFi stopped");
}

void wifiLinkSetPowerSave(int level)
{
    wifi_ps_type_t psType = WIFI_PS_NONE;
    const char* name = "NONE";
    if (level == 1) {
        psType = WIFI_PS_MIN_MODEM;
        name = "MIN_MODEM";
    } else if (level == 2) {
        psType = WIFI_PS_MAX_MODEM;
        name = "MAX_MODEM";
    } else if (level != 0) {
        LOG_WIFI_WARN("Invalid power-save level: %d", level);
        return;
    }
    if (s_appliedPsLevel.load() == level) {
        return;  // 变更才下（功耗策略每帧调用此接口）
    }
    esp_err_t err = esp_wifi_set_ps(psType);
    if (err == ESP_OK) {
        s_appliedPsLevel.store(level);
        LOG_WIFI_INFO("WiFi RX power-save -> %s", name);
    } else {
        LOG_WIFI_ERROR("esp_wifi_set_ps failed: %s", esp_err_to_name(err));
    }
}

bool wifiLinkSetTxPowerLow(bool lowPower)
{
    if (s_appliedTxLow.load() == (lowPower ? 1 : 0)) {
        return true;  // 变更才下
    }
    // 发射功率单位 0.25dBm（34≈8.5dBm / 78≈19.5dBm）
    int8_t power = lowPower ? 34 : 78;
    esp_err_t err = esp_wifi_set_max_tx_power(power);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("esp_wifi_set_max_tx_power failed: %s", esp_err_to_name(err));
        return false;
    }
    s_appliedTxLow.store(lowPower ? 1 : 0);
    LOG_WIFI_INFO("WiFi TX power -> %s", lowPower ? "8.5dBm" : "19.5dBm");
    return true;
}

void wifiLinkStartCli()
{
    if (s_cliTaskHandle != nullptr) {
        LOG_WIFI_WARN("WiFi CLI task already started");
        return;
    }
    BaseType_t ok = xTaskCreatePinnedToCore(&cliTask, "SerialWifi", 3072, nullptr, 1,
                                            &s_cliTaskHandle, 0);
    if (ok != pdPASS) {
        s_cliTaskHandle = nullptr;
        LOG_WIFI_ERROR("Failed to create WiFi CLI task");
        return;
    }
    LOG_SYSTEM_INFO("Serial WiFi config ready. Type 'wifi set <SSID> <PASSWORD>' to configure.");
}
