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

constexpr const char* kNvsNamespace = "wifi";  // NVS 抽屉名（和 config_store 的 "cfg" 分开）
constexpr const char* kKeySsid = "ssid";  // WiFi 名字的键名
constexpr const char* kKeyPass = "pass"; // WiFi 密码的键名

constexpr int kMaxConnectAttempts = 5;  // 重连次数
constexpr uint32_t kBackoffBaseMs = 2000; // 退避基数——第 1 次重连等 2 秒
constexpr uint32_t kBackoffMaxMs = 30000; // 退避上限——等最多 30 秒

std::atomic<WifiState> s_state{WifiState::Idle};  // Wifi当前状态，初始化为空闲未连接状态（全局原子性变量）
// 凭据缓存跨任务读写（CLI 任务写、菜单/连接任务读），必须互斥
WifiCredentials s_creds; // 凭据缓存（连接时要用，别每次都读 NVS）
std::mutex s_credsMutex;  // 互斥锁

// 省电/发射功率已应用值缓存：功耗策略每帧调用，只在变更时真正下指令（初始值 -1 = "还没应用过任何档位）
/* 已应用的省电档位——功耗策略每帧调 wifiLinkSetPowerSave，值没变就不真改（缓存对比，省得每帧都调 WiFi 驱动）*/
std::atomic<int> s_appliedPsLevel{-1};  
/*同理，发射功率的缓存*/
std::atomic<int> s_appliedTxLow{-1};

std::atomic<bool> s_initialized{false};  // 组件初始化标志
std::atomic<bool> s_wifiInited{false}; // WiFi驱动初始化状态
std::atomic<bool> s_wifiStarted{false}; // WiFi 启动状态
std::atomic<bool> s_stopInProgress{false}; // 正在停机——深睡流程在关 WiFi 时别再发起连接（防打架）
std::atomic<bool> s_everConnected{false}; // 是否曾经连接过 WiFi
std::atomic<int> s_connectAttempts{0}; // 连接尝试次数（重连次数 5 次，从 0 开始计数）

bool s_netifStackInited = false; // 网络栈初始化标志
bool s_handlersRegistered = false; // 事件处理器注册标志
esp_netif_t* s_staNetif = nullptr; // 网络接口句柄（指针）（STA 网卡的"遥控器"查 IP、配参数用）
esp_event_handler_instance_t s_wifiEventInst = nullptr; // WiFi 事件处理句柄
esp_event_handler_instance_t s_ipEventInst = nullptr; // IP 事件处理句柄
esp_timer_handle_t s_reconnectTimer = nullptr; // 重连定时器句柄
TaskHandle_t s_cliTaskHandle = nullptr; // 	CLI 任务句柄

// NVS
// 确保NVS已经就绪的函数：
bool ensureNvsReady()
{
    nvs_handle_t probe;  // 抽屉空间变量
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &probe);  // 打开抽屉
    // 判断打开是否正常
    if (err == ESP_OK) {  
        nvs_close(probe); // 正常的话就先关掉（以此测试NVS没有问题）
        return true;
    }
    // 如果是 NVS 还没初始化就可以往下修，但是对于其他错误就立刻返沪
    if (err != ESP_ERR_NVS_NOT_INITIALIZED) {  // 不是初始化错误的其他错误
        LOG_WIFI_ERROR("nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_flash_init();   // 初始化重试
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {  // 如果是NVS满了 或者 遇到旧版本报错直接返回
        LOG_WIFI_WARN("NVS partition unusable (%s), erasing...", esp_err_to_name(err));
        err = nvs_flash_erase();  // 擦除NVS
        if (err == ESP_OK) err = nvs_flash_init();  // 重新初始化一遍
    }
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("NVS init failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool nvsGetStr(nvs_handle_t handle, const char* key, std::string& value)
{
    size_t len = 0;  // 先问长度并保存到len
    esp_err_t err = nvs_get_str(handle, key, nullptr, &len); // 传 nullptr = "我不取数据，只问你多长"
    if (err != ESP_OK || len == 0) return false;
    std::string buf(len, '\0'); // 按长度造缓冲区（len 个字符，全填空）
    err = nvs_get_str(handle, key, buf.data(), &len); // 取货
    if (err != ESP_OK) return false;
    if (len > 0) buf.resize(len - 1);  // 去掉结尾 \0（C 字符串自带结束符，C++ string 不用）
    value = buf;  // 交给调用者（引用变量，把拿到的传出去）
    return true;
}

// 连接辅助函数
// 把 WiFi 密码"塞进"WiFi 驱动
bool applyStaConfig()
{
    wifi_config_t wc;  // 创建一个官方的wifi配置的结构体
    memset(&wc, 0, sizeof(wc));  // 清空结构体
    {
        std::lock_guard<std::mutex> lock(s_credsMutex); // 凭据可能被 CLI 改，上锁
        size_t n = s_creds.ssid.size();   // 获取本项目设置的SSID 长度
        // 防溢出，拷贝前先限长（wc.sta.ssid 官方的配置结构体是固定大小的数组（32 字节），但是用户设定的可能超过这个长度）
        if (n >= sizeof(wc.sta.ssid)) n = sizeof(wc.sta.ssid) - 1; 
        memcpy(wc.sta.ssid, s_creds.ssid.c_str(), n);
        n = s_creds.password.size();   // 获取设置的wifi密码长度
        // 防溢出，拷贝前先限长（wc.sta.password 官方的配置结构体是固定大小的数组）
        if (n >= sizeof(wc.sta.password)) n = sizeof(wc.sta.password) - 1;
        memcpy(wc.sta.password, s_creds.password.c_str(), n); // 把设置的ssid和pass都写进这个官方的wifi配置结构体里
    }
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);  // 配置生效
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("esp_wifi_set_config failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

// 退避重连函数
void scheduleReconnect()
{
    if (s_reconnectTimer == nullptr) return;
    int shift = s_connectAttempts.load() - 1;  // 重试次数 - 1（限制在 0~4）
    if (shift < 0) shift = 0;
    if (shift > 4) shift = 4;
    uint32_t delayMs = kBackoffBaseMs << shift; // 退避时间（毫秒）每一次"翻倍"
    // 退避时间不能超过最大时间
    if (delayMs > kBackoffMaxMs) delayMs = kBackoffMaxMs;
    esp_timer_stop(s_reconnectTimer);  // 先停旧的（可能还有没触发的旧定时器）
    esp_err_t err = esp_timer_start_once(s_reconnectTimer, static_cast<uint64_t>(delayMs) * 1000ULL); // 启动新的一次性定时器
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("reconnect timer start failed: %s", esp_err_to_name(err));
    }
}

// 重连闹钟到点后的回调（定时器到时间就调用这个函数）
void reconnectTimerCb(void*)
{
    if (!s_initialized.load() || s_stopInProgress.load()) return;
    WifiState st = s_state.load();  // 获取当前wifi状态
    // 只有"连接中"或"断了"才该重连（连上了/彻底失败就不动）
    if (st == WifiState::Connecting || st == WifiState::Disconnected) {
        LOG_WIFI_INFO("WiFi reconnecting (attempt %d)...", s_connectAttempts.load() + 1);
        s_state.store(WifiState::Connecting); // 写入全局变量（状态机 → 连接中）
        esp_wifi_connect(); // 发起连接
    }
}

// WiFi 断开事件的处理器
void handleDisconnected(int reason)
{
    if (!s_initialized.load() || s_stopInProgress.load()) {
        s_state.store(WifiState::Idle);  // 没有初始化 或者 深睡停机就回归空闲状态
        return;  // 这两种情况不进行重连
    }
    // 重连逻辑
    WifiState st = s_state.load();   // 读取当前wifi状态
    s_connectAttempts.fetch_add(1);  // 重连次数原子性加1
    // 分支1：之前是 Connected（连着的断了）
    if (st == WifiState::Connected) {
        s_state.store(WifiState::Disconnected);  // 更新状态连接断开
        LOG_WIFI_WARN("WiFi disconnected (reason=%d), auto-reconnect", reason);
        scheduleReconnect();  // 定退避闹钟重连
    }
    // 分支2：之前是 Connecting/Disconnected（正在尝试中又失败了）
    else if (st == WifiState::Connecting || st == WifiState::Disconnected) {
        // 分支2.1：之前有连接过，连过就坚持连
        if (s_everConnected.load()) {
            s_state.store(WifiState::Disconnected);
            LOG_WIFI_WARN("WiFi reconnect failed (reason=%d), attempt=%d",reason, s_connectAttempts.load());
            scheduleReconnect();
        }
        // 分支2.2：尝试次数 ≥ 5 直接放弃
        else if (s_connectAttempts.load() >= kMaxConnectAttempts) {
            s_state.store(WifiState::Failed);
            LOG_WIFI_ERROR("WiFi connect failed after %d attempts (reason=%d)",s_connectAttempts.load(), reason);
        }
        // 其他（没连过且 < 5 次）继续重连
        else {
            s_state.store(WifiState::Connecting);
            LOG_WIFI_WARN("WiFi connect attempt %d failed (reason=%d), retrying",s_connectAttempts.load(), reason);
            scheduleReconnect();  // 定退避闹钟重连
        }
    }
}

// WiFi 事件的总调度中心
void wifiEventHandler(void*, esp_event_base_t base, int32_t id, void* data)
{
    // WiFi 事件（硬件层面）
    if (base == WIFI_EVENT) {
        // 具体wifi时间id
        switch (id) {
            // WiFi 启动了
            case WIFI_EVENT_STA_START:
                s_wifiStarted.store(true);  // 标记wifi已启动
                // 如果当前状态是连接中，就发起连接
                if (s_state.load() == WifiState::Connecting) {esp_wifi_connect();}
                break;
            // WiFi 停了
            case WIFI_EVENT_STA_STOP:
                s_wifiStarted.store(false);  // 标记wifi已停止
                break;
            // WiFi 断了
            case WIFI_EVENT_STA_DISCONNECTED: {
                int reason = -1; // 返回原因码
                if (data != nullptr) {
                    // 从 data 里挖出原因码（为什么断）→ 交给 handleDisconnected（状态机处理）
                    reason = static_cast<int>(static_cast<const wifi_event_sta_disconnected_t*>(data)->reason);
                }
                handleDisconnected(reason);  // 交给 handleDisconnected（状态机处理）
                break;
            }
            default: break;
        }
    }
    // IP 事件分支（拿到 IP = 真正连上了！）
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_state.store(WifiState::Connected);  // 更新wifi状态为已连上
        s_everConnected.store(true);  // 曾经连上过
        s_connectAttempts.store(0);   // 重连计数器清零
        if (s_reconnectTimer != nullptr) {esp_timer_stop(s_reconnectTimer);} // 重连计时器没到就不重连
        // 提取ip地址
        const ip_event_got_ip_t* got = static_cast<const ip_event_got_ip_t*>(data);
        if (got != nullptr) {LOG_WIFI_INFO("WiFi connected, IP: " IPSTR, IP2STR(&got->ip_info.ip));}
        else {LOG_WIFI_INFO("WiFi connected");}
    }
}

// 查询 STA 网卡的当前 IP 并格式化成字符串
void formatCurrentIp(char* buf, size_t bufLen)
{
    if (s_staNetif != nullptr) {  // 确保网卡存在
        esp_netif_ip_info_t info;
        if (esp_netif_get_ip_info(s_staNetif, &info) == ESP_OK) { // 询问网卡ip信息
            snprintf(buf, bufLen, IPSTR, IP2STR(&info.ip)); // 把 IP 翻译成字符串（IPSTR格式串（类似 "%d.%d.%d.%d"））
            return;
        }
    }
    snprintf(buf, bufLen, "0.0.0.0");  // 网卡不存在返回这个
}

// 去掉字符串首尾的空白字符（空格、Tab、换行）——串口命令输入的清理工具
void trimInPlace(std::string& s)
{
    const char* kWs = " \t\r\n";
    // 中文输入法常打出全角空格（UTF-8: E3 80 80），统一归一成 ASCII 空格再修剪
    size_t pos = 0;
    // 找全角空格（npos是std::string 类自带的静态常量，很大的数作为查找边界和未找到结束点）：
    while ((pos = s.find("\xE3\x80\x80", pos)) != std::string::npos) {
        s.replace(pos, 3, " ");  // 将三个的空格字节替换成ASCII的空格
        ++pos; // 继续下一个
    }
    size_t b = s.find_first_not_of(kWs); // 找第一个"不是空白"的位置（正文开头）
    if (b == std::string::npos) {  // 如果b是npos最大边界说明没找到有效字符，也就是整串都是空白
        s.clear();  // 清空字符串，然后返回
        return;
    }
    size_t e = s.find_last_not_of(kWs); // 找最后一个"不是空白"的位置（正文结尾）
    s = s.substr(b, e - b + 1);  // 截取中间的正文
}

// CLI（Command Line Interface（命令行界面））
// CLI 命令处理函数
void handleCliLine(std::string line)
{
    trimInPlace(line);   // 去掉首位空白
    if (line.empty()) return;  // 空行直接返回

    // 回显收到的行：串口监视器不回显，没有这行用户不知道命令有没有进去
    printf("> %s\n", line.c_str());

    const std::string kSetPrefix = "wifi set ";
    //  "wifi set " 命令
    if (line.rfind(kSetPrefix, 0) == 0) {  // 从后往前找，如果最后找到的位置是0，说明开头就是 wifi set 命令
        std::string rest = line.substr(kSetPrefix.size()); // 截取wifi set后面的内容
        std::string ssid;
        std::string pass;
        if (!rest.empty() && rest[0] == '"') {  // 引号包裹的是SSID
            // 引号形式：wifi set "带空格的名字" 密码
            size_t close = rest.find('"', 1);  // 从位置 1 开始找第二个引号
            if (close != std::string::npos && close > 1) {  //找到后引号位置
                ssid = rest.substr(1, close - 1);   // 后引号前面的是SSID
                pass = rest.substr(close + 1);  // 后引号后面的就是密码
                trimInPlace(pass);   // 密码去首尾空白
            }
        }
        else {
            // 无引号形式：最后一个空格切分——空格全归 SSID，末段归密码
            // （支持 wifi set REDMI Turbo 4 18128260809）
            size_t lastSp = rest.rfind(' ');  // 从后往前找到第一个空格
            if (lastSp != std::string::npos && lastSp > 0) {  // 找到空格位置
                ssid = rest.substr(0, lastSp);  // 最后一个空格之前的都是ssid
                pass = rest.substr(lastSp + 1); // 之后的都是密码
            }
        }
        // 解析文本之后需要判断ssid和密码是否为空，也就是无效
        if (!ssid.empty()) { // ssid不为空，有效
            wifiLinkSaveCredentials(ssid, pass);  // 保存ssid和密码
            printf("OK: saved SSID=%s\n", ssid.c_str()); // 输出
            wifiLinkConnectAsync();  // 保存即发起连接，省一步 wifi connect
            printf("OK: connecting...\n");
        }
        else { // ssid为空，无效
            printf("Usage: wifi set <SSID> <PASSWORD>\n");
            printf("  SSID with spaces: wifi set \"My WiFi Name\" <PASSWORD>\n");
        }
    }
    //  "wifi show" 命令（不需要看后面有没有参数，纯命令）
    else if (line == "wifi show") {  // 直接判断是否等于"wifi show"
        std::lock_guard<std::mutex> lock(s_credsMutex); // 加锁，确保线程安全
        printf("SSID: %s\nPASSWORD: %s\n", s_creds.ssid.c_str(), s_creds.password.c_str());  // 输出ssid和密码
    }
    //  "wifi clear" 命令
    else if (line == "wifi clear") {  // 直接判断是否等于"wifi clear"
        wifiLinkClearCredentials();   // 清空ssid和密码
        printf("OK: config cleared\n");
    }
    //  "wifi connect" 命令
    else if (line == "wifi connect") { // 直接判断是否等于"wifi connect"
        wifiLinkConnectAsync();  // 发起连接
        printf("OK: connecting...\n");
    }
    //  "wifi status" 命令
    else if (line == "wifi status") {  // 直接判断是否等于"wifi status"
        const char* status = wifiLinkIsConnected() ? "CONNECTED" : "DISCONNECTED"; // 当前连接状态
        char ipBuf[16]; // 	16 字节缓冲区（装 "192.168.1.105" 这种字符串）
        formatCurrentIp(ipBuf, sizeof(ipBuf)); // 查当前 IP，写进缓冲区
        printf("Status: %s, IP: %s\n", status, ipBuf); // 打印结果
    }
    //  其他不明命令
    else {
        printf("Unknown command: '%s'\n", line.c_str());
        printf("Commands: wifi set/show/clear/connect/status\n");
    }
    // printf 的输出不是立刻发出去的——先存在缓冲区里，攒够了才发（效率优化）。
    // 但串口终端需要立刻看到反馈——用户敲了命令，马上要知道"执行了没有"：
    fflush(stdout);  // 强制立刻发出去
}

// 串口命令接收任务（循环读串口的输入拿去解析）
void cliTask(void*)
{
    char buf[160];  // 160 字节缓冲区（一行命令）
    while(true) {
        // fgets从串口读一行（回车换行为止）——阻塞等用户敲命令
        if (fgets(buf, static_cast<int>(sizeof(buf)), stdin) == nullptr) {
            vTaskDelay(pdMS_TO_TICKS(100));  // 没读到（超时/出错）→ 延时 100ms → 继续等
            continue;
        }
        std::string line(buf);  // 读到的内容包成 string
        handleCliLine(line);   // 送去解析函数处理
    }
}

}   // namespace

// 公共API函数：
// 初始化函数
bool wifiLinkInit()
{
    if (s_initialized.load()) return true;  // 已初始化，直接返回

    if (!ensureNvsReady()) return false;  // 判断NVS是否还在

    if (!s_netifStackInited) {   // 网卡没有开的话就开
        esp_err_t err = esp_netif_init();  // 装网卡驱动
        // 成功和装过都可以过
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            LOG_WIFI_ERROR("esp_netif_init failed: %s", esp_err_to_name(err));
            return false;
        }
        s_netifStackInited = true;  // 设置网卡状态
    }
    // 事件循环
    esp_err_t err = esp_event_loop_create_default();  // 建"通知收发室"（有它 wifiEventHandler 收不到任何通知）
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        LOG_WIFI_ERROR("esp_event_loop_create_default failed: %s", esp_err_to_name(err));
        return false;
    }
    // 创建STA网卡（拿句柄存进 s_staNetif（查 IP 用它））
    if (s_staNetif == nullptr) {  // 没有网卡九创建
        s_staNetif = esp_netif_create_default_wifi_sta();  // 创建STA
        if (s_staNetif == nullptr) {
            LOG_WIFI_ERROR("esp_netif_create_default_wifi_sta failed");
            return false;
        }
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();  // WIFI默认配置
    err = esp_wifi_init(&cfg);  // esp的wifi初始化函数
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("esp_wifi_init failed: %s", esp_err_to_name(err));
        return false;
    }
    s_wifiInited.store(true);   // 初始化完毕并标志

    if (!s_handlersRegistered) {  // 事件处理函数没有注册的话就注册
        // 注册 WIFI_EVENT 事件处理函数（ESP_EVENT_ANY_ID：任何时间都要，注册回调函数，回调函数的参数为空就写nullptr注册之后返回的句柄放到全局变量s_wifiEventInst）
        err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  &wifiEventHandler, nullptr,
                                                  &s_wifiEventInst);
        if (err != ESP_OK) {
            LOG_WIFI_ERROR("WIFI_EVENT handler register failed: %s", esp_err_to_name(err));
            return false;
        }
        // 注册 IP_EVENT 事件处理函数（道理同上）
        err = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID,
                                                  &wifiEventHandler, nullptr,
                                                  &s_ipEventInst);
        if (err != ESP_OK) {
            LOG_WIFI_ERROR("IP_EVENT handler register failed: %s", esp_err_to_name(err));
            return false;
        }
        s_handlersRegistered = true;  // 标记回调函数已注册
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);  // 设置wifi模式为STA（也就是连别人热点）
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("esp_wifi_set_mode failed: %s", esp_err_to_name(err));
        return false;
    }

    s_connectAttempts.store(0);      // 清空重连次数
    s_everConnected.store(false);    // 设置连接状态为未曾连接过
    s_state.store(WifiState::Idle);  // 设置当前wifi为空闲状态
    s_initialized.store(true);       // 初始化标记

    if (s_reconnectTimer == nullptr) {   // 创建重连定时器
        esp_timer_create_args_t timerArgs = {};  // 定时器配置结构体（清零）
        timerArgs.callback = &reconnectTimerCb;  // 定时器到点回调的函数
        timerArgs.arg = nullptr;  // 传给回调的额外参数（这里是没有）
        timerArgs.dispatch_method = ESP_TIMER_TASK; // 任务触发模式（非中断）
        timerArgs.name = "wifi_reconnect";  // 定时器名字
        err = esp_timer_create(&timerArgs, &s_reconnectTimer); // 创建定时器句柄存进 s_reconnectTimer
        if (err != ESP_OK) {
            LOG_WIFI_ERROR("esp_timer_create failed: %s", esp_err_to_name(err));
            s_initialized.store(false);
            return false;
        }
    }

    LOG_WIFI_INFO("WiFi link initialized");

    WifiCredentials creds;
    if (wifiLinkLoadCredentials(creds)) {wifiLinkConnectAsync();}  // 从NVS直接读密码然后连接wifi
    else {LOG_WIFI_WARN("No WiFi config. Use serial: wifi set <SSID> <PASSWORD>");} // 没有读到就打印日志
    return true;
}

bool wifiLinkSaveCredentials(const std::string& ssid, const std::string& pass)
{
    if (ssid.empty()) {  // 检验参数合法性
        LOG_WIFI_WARN("Save failed: empty SSID");
        return false;
    }
    if (!ensureNvsReady()) return false;  // 判断NVS是否存在

    nvs_handle_t handle;  // NVS句柄
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);  // 打开抽屉读写
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }
    // 存 WiFi 名（ssid）
    err = nvs_set_str(handle, kKeySsid, ssid.c_str());
    if (err == ESP_OK) err = nvs_set_str(handle, kKeyPass, pass.c_str());  // ssid存成功了才存密码
    if (err == ESP_OK) err = nvs_commit(handle); // 密码也成功了就直接提交
    nvs_close(handle);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("Save WiFi credentials failed: %s", esp_err_to_name(err));
        return false;
    }
    { // 上锁大括号之内的（没有大括号规定范围就会上锁持续到函数结束，这太久了）
        std::lock_guard<std::mutex> lock(s_credsMutex);  
        s_creds.ssid = ssid;       // 保存ssid到全局变量
        s_creds.password = pass;   // 保存密码到全局变量
    }  // 离开大括号 → 自动解锁
    LOG_WIFI_INFO("WiFi config saved: SSID=%s", ssid.c_str());
    return true;
}

// 从 Flash 读 WiFi 密码
bool wifiLinkLoadCredentials(WifiCredentials& out)
{
    if (!ensureNvsReady()) return false; // 判断NVS是否存在

    nvs_handle_t handle; // NVS句柄
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READONLY, &handle); // 打开抽屉只读模式
    if (err != ESP_OK) {
        LOG_WIFI_WARN("No WiFi config found");
        return false;
    }
    std::string ssid;  // 临时变量，用于存储读取到的ssid
    std::string pass;  // 临时变量，用于存储读取到的密码
    bool ok = nvsGetStr(handle, kKeySsid, ssid); // 调用内部函数读取ssid
    if (ok) nvsGetStr(handle, kKeyPass, pass);  // 密码允许为空（开放网络）
    nvs_close(handle);  // 关掉抽屉
    if (!ok || ssid.empty()) {  // 读取ssid失败或者ssid是空串就是失败
        LOG_WIFI_WARN("No WiFi config found");
        return false;
    }
    out.ssid = ssid;       // 填写NVS读取到的ssid传入WifiCredentials
    out.password = pass;   // 填写NVS读取到的密码传入WifiCredentials
    {  // 上锁
        std::lock_guard<std::mutex> lock(s_credsMutex);
        s_creds = out;  // 保存WifiCredentials到全局变量（更新全局变量）
    }
    LOG_WIFI_INFO("WiFi config loaded: SSID=%s", ssid.c_str());
    return true;
}


// 清除NVS中的WiFi配置
bool wifiLinkClearCredentials()
{
    if (!ensureNvsReady()) return false;

    nvs_handle_t handle;
    // 读写方式打开抽屉
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("nvs_open failed: %s", esp_err_to_name(err));
        return false;
    }
    // 不存在时忽略
    nvs_erase_key(handle, kKeySsid);  // 删除ssid
    nvs_erase_key(handle, kKeyPass);  // 删除密码
    err = nvs_commit(handle);  // 上传修改到NVS保存
    nvs_close(handle);  // 关闭
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("Clear WiFi credentials failed: %s", esp_err_to_name(err));
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(s_credsMutex);
        s_creds.ssid.clear();     // 清除全局变量的ssid
        s_creds.password.clear(); // 清除全局变量的密码
    }
    LOG_WIFI_INFO("WiFi config cleared");
    return true;
}

// Wifi连接函数（异步连接 WiFi 的"总指挥"，手动连接）
void wifiLinkConnectAsync()
{
    if (!s_initialized.load()) {  // 没初始化就先初始化
        LOG_WIFI_WARN("wifi link not initialized, initializing first...");
        if (!wifiLinkInit()) return;
        return;  // Init 内已有凭据会自动连接
    }
    std::string ssidSnapshot;  // ssid的快照
    {
        std::lock_guard<std::mutex> lock(s_credsMutex);
        ssidSnapshot = s_creds.ssid;  // 先拷贝全局变量的ssid到ssidSnapshot
    }
    if (ssidSnapshot.empty()) {  // 没有ssid待变没有wifi凭据
        LOG_WIFI_WARN("No WiFi credentials, use: wifi set <SSID> <PASSWORD>");
        return;
    }
    WifiState st = s_state.load();  // 获取当前wifi状态
    if (st == WifiState::Connected) {  // 已经连接
        LOG_WIFI_INFO("WiFi already connected");
        return;
    }
    if (st == WifiState::Connecting) {  // 正在连接
        LOG_WIFI_INFO("WiFi already connecting");
        return;
    }
    s_connectAttempts.store(0);  // 重置连接尝试次数
    if (s_reconnectTimer != nullptr) {esp_timer_stop(s_reconnectTimer);} // 手动重连的话定时器就先停止
    if (!applyStaConfig()) return;  // 把密码塞进 WiFi 驱动
    s_state.store(WifiState::Connecting);  // 改变状态
    LOG_WIFI_INFO("Connecting to WiFi: %s ...", ssidSnapshot.c_str());
    if (s_wifiStarted.load()) {esp_wifi_connect();} // wifi开了就直接连接
    else {esp_wifi_start();} // STA_START 事件里发起 connect
}

// 查询当前wifi是否处于已连接状态
bool wifiLinkIsConnected(){return s_state.load() == WifiState::Connected;}

// 获取当前wifi状态
WifiState wifiLinkGetState(){return s_state.load();}

// 关闭wifi连接函数
void wifiLinkStop()
{
    if (!s_initialized.load() && !s_wifiInited.load()) return;

    s_stopInProgress.store(true);  // 先设置全局变量为停止连接（防止产生新的连接）
    // 停止定时器的自动重连
    if (s_reconnectTimer != nullptr) {esp_timer_stop(s_reconnectTimer);}
    if (s_wifiInited.load()) {
        esp_wifi_disconnect();  // 断开wifi连接
        if (s_wifiStarted.load()) {
            esp_wifi_stop();  // 停 WiFi 硬件
            s_wifiStarted.store(false);   // 设置wifi为未开启状态
        }
        esp_wifi_deinit();  // 设置未初始化
        s_wifiInited.store(false);  // 更改wifi初始化状态
    }
    s_initialized.store(false);   // 更改wifi组件初始化状态
    s_everConnected.store(false);
    s_connectAttempts.store(0);
    s_state.store(WifiState::Idle);
    s_stopInProgress.store(false);
    // 重启后硬件回到默认，缓存失效
    s_appliedPsLevel.store(-1);   // 重置省电档位
    s_appliedTxLow.store(-1);    // 重置发射功率
    LOG_WIFI_INFO("WiFi stopped");
}

// 设置 WiFi 省电模式
void wifiLinkSetPowerSave(int level)
{
    wifi_ps_type_t psType = WIFI_PS_NONE;  // 官方提供的wifi省电模式枚举变量，初始设置为不省电模式
    const char* name = "NONE";  // 当前模式的名称
    // 用户设置等级为1
    if (level == 1) {
        psType = WIFI_PS_MIN_MODEM;  // 修改省电模式为轻微省电
        name = "MIN_MODEM";  // 修改名字
    }
    // 用户设置等级为2
    else if (level == 2) {
        psType = WIFI_PS_MAX_MODEM;  // 修改电量模式为深度省电
        name = "MAX_MODEM";  // 修改名字
    }
    else if (level != 0) {  // 其他等级输出警告
        LOG_WIFI_WARN("Invalid power-save level: %d", level);
        return;
    }
    if (s_appliedPsLevel.load() == level) {return;} // 变更才下（功耗策略每帧调用此接口）
    esp_err_t err = esp_wifi_set_ps(psType);  // 设置省电模式
    if (err == ESP_OK) {
        s_appliedPsLevel.store(level);
        LOG_WIFI_INFO("WiFi RX power-save -> %s", name);
    }
    else {LOG_WIFI_ERROR("esp_wifi_set_ps failed: %s", esp_err_to_name(err));}

}

// 设置 WiFi 发射功率
/*
lowPower = true  1  → 34 → 8.5dBm（弱信号，省电）
lowPower = false 0  → 78 → 19.5dBm（强信号，满功率）

翻译功率值
34 × 0.25 = 8.5dBm
78 × 0.25 = 19.5dBm
*/
bool wifiLinkSetTxPowerLow(bool lowPower)
{
    // 读取当前wifi的发射功率
    if (s_appliedTxLow.load() == (lowPower ? 1 : 0)) {return true;}// 变更才下
    int8_t power = lowPower ? 34 : 78;  // 根据参数选择发射功率（低，高）
    esp_err_t err = esp_wifi_set_max_tx_power(power);  // 设置功率
    if (err != ESP_OK) {
        LOG_WIFI_ERROR("esp_wifi_set_max_tx_power failed: %s", esp_err_to_name(err));
        return false;
    }
    s_appliedTxLow.store(lowPower ? 1 : 0);  // 保存设置
    LOG_WIFI_INFO("WiFi TX power -> %s", lowPower ? "8.5dBm" : "19.5dBm");
    return true;
}

// 启动串口配网任务（跑 cliTask（读命令的"收件员"））
void wifiLinkStartCli()
{
    if (s_cliTaskHandle != nullptr) {  // 没有创建句柄直接返回
        LOG_WIFI_WARN("WiFi CLI task already started");
        return;
    }
    BaseType_t ok = xTaskCreatePinnedToCore(&cliTask, "SerialWifi", 3072, nullptr, 1, &s_cliTaskHandle, 0);  // 创建任务
    if (ok != pdPASS) {
        s_cliTaskHandle = nullptr;
        LOG_WIFI_ERROR("Failed to create WiFi CLI task");
        return;
    }
    LOG_SYSTEM_INFO("Serial WiFi config ready. Type 'wifi set <SSID> <PASSWORD>' to configure.");
}