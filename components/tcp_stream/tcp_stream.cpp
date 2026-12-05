#include "tcp_stream.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#include <errno.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_timer.h"
#include "lwip/sockets.h"

#include "frame_buffer.h"
#include "logger.h"


namespace {
// 常量定义
const size_t   kMaxRecvBufferSize             = 1024;   // 最大接收缓冲区（未读字节数）
const uint32_t kConnectTimeoutMs              = 15000;  // 已收到载荷后的空闲超时
const uint32_t kInitialClientSilentTimeoutMs  = 20000;  // 接通后无载荷静默超时
const uint32_t kPostAcceptConnectedGraceMs    = 1200;   // 新连接宽限（防误判秒断）
const uint32_t kTransientDisconnectDebounceMs = 1200;   // 断开抖动去重
const uint32_t kConnectedCheckIntervalMs      = 200;    // 底层连接探测限频
const uint8_t  kDefaultToneVolume             = 50;     // TONE 无音量字节时的默认音量

// 蜂鸣器回调的函数指针类型
using ToneHandler = void (*)(uint16_t freqHz, uint16_t durMs, uint8_t volume);

// 模块状态
uint16_t s_port       = 13000;   // 监听端口号
int      s_listenFd   = -1;      // 监听 socket（已接通的通话线路——用来收发数据）
int      s_clientFd   = -1;      // 客户端 socket 的文件描述符，是一个整数编号，操作系统给每个打开的"网络连接"分配的号码
std::atomic<bool> s_clientConnected{false};  // 连接状态标识
std::atomic<bool> s_stopPending{false};      // 停机标识
SemaphoreHandle_t s_clientMutex = nullptr;   // 互斥锁

ToneHandler s_toneHandler = nullptr;  // 蜂鸣器回调函数指针

// 接收重组：recvHead 为未消费数据起始偏移，避免频繁 erase() 的 O(n) 搬移
std::vector<uint8_t> s_recvBuffer;  // 接收缓冲区——收到的字节先堆这
size_t s_recvHead = 0;              // 已消费位置——从这里开始是"新数据"
// （已处理的不搬走，用偏移跳过）

// 重复显示帧去重
std::vector<uint8_t> s_lastDisplayPacket;  // 上一个显示帧的备份
uint32_t s_duplicateDisplayPackets = 0;    // 重复帧计数
uint32_t s_lastDuplicateLogMs = 0;         // 上次打"重复帧"日志的时刻（防刷屏）
// 上位机可能重发同一帧（网络重传/软件 bug）——和上帧完全一样就不处理（省 CPU 和 LCD 写入）

// 客户端看门狗状态
uint32_t s_lastClientActivity = 0;            // 上次收到数据的时刻
bool     s_clientHasReceivedPayload = false;  // 收过真数据吗（不只心跳）
bool     s_connectedCached = false;           // 连接状态缓存
uint32_t s_lastConnectedCheckMs = 0;          // 上次检查连接的时刻
uint32_t s_disconnectSuspectSinceMs = 0;      // 断开怀疑时间（从上次检查到当前）

// 心跳计数
uint32_t s_heartbeatCount = 0;

// 获取时间的函数（包装）
uint32_t nowMs() {return static_cast<uint32_t>(esp_timer_get_time() / 1000);}

// 解析帧率：packet[3..4] 大端（字节 3~4：帧间隔（parseFrameInterval 提取这个））
// packet[3] = 0x00（高字节）
// packet[4] = 0x32（低字节）
uint16_t parseFrameInterval(const std::vector<uint8_t>& packet)
{
    if (packet.size() < 5) return 0;  // 帧太短（不足 5 字节）→ 返回 0（立即帧）
    // 普通帧：高字节左移 8 位（放到高位），低字节拼上（补低位），两者合成 16 位数
    return static_cast<uint16_t>((uint16_t(packet[3]) << 8) | uint16_t(packet[4]));
}

// 判断是否为心跳包（4 字节固定格式，收到就刷新"最后活跃时间"）
// 心跳帧格式[AA][55][04][02]
bool isHeartbeatPacket(const std::vector<uint8_t>& packet)
{
    return packet.size() == 4 &&
           packet[0] == 0xAA &&
           packet[1] == 0x55 &&
           packet[2] == 0x04 &&
           packet[3] == 0x02;
}

// 判断这个帧是不是蜂鸣器的远程响铃命令
// V2 TONE 命令包：[AA][55][LEN][0x20][0x02][seq][freqH][freqL][durH][durL][optional volume]
bool isToneCommandPacket(const std::vector<uint8_t>& packet) {
    if (packet.size() != 10 && packet.size() != 11) return false;  // 长度不是10或者11的不是TONE帧（因为最后一个volume音量是自选的）
    if (packet[0] != 0xAA || packet[1] != 0x55) return false; // 不是协议帧就拒
    if (packet[2] != packet.size()) return false;  // LEN 字节须与实际长度一致，防显示帧被误吞
    if (packet[3] != 0x20 || packet[4] != 0x02) return false;  // 命令标识是 TONE 类型
    return true;
}

// 处理 TONE 命令帧
bool handleToneCommandPacket(const std::vector<uint8_t>& packet)
{
    if (!isToneCommandPacket(packet)) {return false;}  // 不是TONE帧直接返回

    // 提取帧的数据内容并且拼凑复原
    const uint16_t frequency = static_cast<uint16_t>((uint16_t(packet[6]) << 8) | uint16_t(packet[7]));   // 频率
    const uint16_t duration  = static_cast<uint16_t>((uint16_t(packet[8]) << 8) | uint16_t(packet[9]));   // 响的时长
    uint8_t volume = kDefaultToneVolume;  // 先设默认音量（50）
    if (packet.size() == 11) {  // 11 字节代表帧里带音量字节
        const uint8_t v = packet[10]; // 取帧里的音量
        volume = (v > 100) ? 100 : v;  // 钳位
    }

    if (frequency == 0 || duration == 0) {  // 频率和时长为0忽略这一帧但不是报错
        LOG_NETWORK_WARN("Ignore TONE packet with invalid params: f=%u, d=%u",
            static_cast<unsigned int>(frequency),
            static_cast<unsigned int>(duration));
        return true;
    }

    if (s_toneHandler != nullptr) {  // 回调函数注册没有
        s_toneHandler(frequency, duration, volume);  // 调用回调函数让蜂鸣器工作
        LOG_NETWORK_DEBUG("TONE cmd: f=%uHz d=%ums v=%u",
            static_cast<unsigned int>(frequency),
            static_cast<unsigned int>(duration),
            static_cast<unsigned int>(volume));
    }
    else {LOG_NETWORK_WARN("TONE packet dropped: no tone handler registered");}
    return true;
}

// 查看连接是否还在
bool probeAliveLocked()
{
    if (s_clientFd < 0) return false;
    uint8_t b = 0;  // 一个字节的暂存缓冲区
    const int r = recv(s_clientFd, &b, 1, MSG_PEEK);  // 从接收缓冲区里取一个字节（不移除只偷看）
    if (r > 0) return true;     // r > 0 有数据
    if (r == 0) return false;   // 没有数据
    // errno：全局错误码变量，系统调用失败时操作系统自动设置它，告诉你"为什么失败"
    if (errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR) return true;
    return false;
}

// 查看缓冲区有多少可读字节
int peekAvailableLocked()
{
    if (s_clientFd < 0) return 0;
    uint8_t tmp[256];  // 暂时缓冲区（有256字节就代表有数据是可以读的）
    const int r = recv(s_clientFd, tmp, sizeof(tmp), MSG_PEEK);  // 拿一个字节（不移除）
    return (r > 0) ? r : 0;
}

// 断开连接的函数
void closeClientLocked()
{
    if (s_clientFd >= 0) {
        close(s_clientFd);  // 关闭 socket
        s_clientFd = -1;    // 标记"没连"
    }
}

// 清空缓冲区函数（调用前必须已持有 s_clientMutex）
void cleanupStreamStateLocked()
{
    s_recvBuffer.clear();  // 接收缓冲区清空（全局的这个缓冲区）
    s_recvHead = 0;        // 消费位置归零
    frameBufferClear();    // 帧队列清空（frame_buffer的API）
    s_lastDisplayPacket.clear();  // 去重备份清空
    s_clientHasReceivedPayload = false;  // 重置消息接收状态为没有收到
    s_connectedCached = false;      // 连接探测结果缓存清零
    s_lastConnectedCheckMs = 0;     // 上次探测时刻清零（下次重新计时）
    s_disconnectSuspectSinceMs = 0; // 清零怀疑断开时间
}

// 连接判定
// 新连接 1200ms 宽限期内按已连接处理；之后限频探测底层连接
bool checkClientConnectedLocked(uint32_t t)
{
    // 连接标志没有直接返回
    if (!s_clientConnected.load()) {  
        s_connectedCached = false;  // 标志连接缓存为没有连接
        return false;
    }
    // 新连接宽限期内（1200ms）
    if (!s_clientHasReceivedPayload && (t - s_lastClientActivity) < kPostAcceptConnectedGraceMs){
        s_connectedCached = true;  // 标志已连接
        return true;
    }
    // 限频探测底层连接（200ms 限频）
    if (!s_connectedCached || (t - s_lastConnectedCheckMs) >= kConnectedCheckIntervalMs) {
        s_connectedCached = probeAliveLocked();  // 探测
        s_lastConnectedCheckMs = t;  // 保存检查时间戳
    }
    return s_connectedCached;
}

}   // namespace

// 公共API
// TCP初始化
void tcpStreamInit(uint16_t port)
{
    s_port = port;  // 保存端口号
    if (s_clientMutex == nullptr) {s_clientMutex = xSemaphoreCreateMutex();}  // 造互斥锁
    // 预留容量，减少运行时反复扩容/搬移
    if (s_recvBuffer.capacity() < kMaxRecvBufferSize) {s_recvBuffer.reserve(kMaxRecvBufferSize);}
    /*
    std::vector 的 reserve(n) = "我确定以后要用至少 n 字节，先占好坑"——不分配的话每次 push_back 满了就"搬家"（重新分配+拷贝），浪费时间。提前留 1024 字节的坑，运行时塞数据零搬家。
    */
}

// 创建 TCP 服务端 socket 并开始监听指定端口
bool tcpStreamStart() {
    if (s_listenFd >= 0) {return true;}  // 已在监听：powerPolicy 每帧调用，避免无谓抢锁
    if (s_clientMutex == nullptr) {tcpStreamInit(s_port);}  // 没有互斥锁就去初始化
    // 超时 100ms 获取锁
    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        // 保护 s_listenFd 的读写（tcpStreamStop 可能从另一任务关闭它）
        LOG_NETWORK_WARN("tcpStreamStart: mutex timeout");
        return false;
    }

    bool ok = true;
    if (s_listenFd < 0) {
        // socket 创建：AF_INET	IPv4：协议族、SOCK_STREAM：TCP（面向连接的流式传输）、IPPROTO_TCP：TCP 协议
        const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0) {
            LOG_NETWORK_ERROR("TCP server socket() failed (errno=%d)", errno);
            ok = false;
        }
        else {
            int one = 1; // setsockopt 需要一个 int* 参数指针（"值放哪"），1 = 开、0 = 关
            // setsockopt(SO_REUSEADDR)：允许立即重用处于 TIME_WAIT 状态的端口
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            int nb = 1; // ioctl 需要一个 int* 参数指针（"值放哪"），1 = 设为非阻塞
            ioctl(fd, FIONBIO, &nb);  // 设置 socket 为非阻塞模式

            struct sockaddr_in addr;  // 配置地址结构体
            memset(&addr, 0, sizeof(addr));  // 清空结构体
            addr.sin_family = AF_INET;  // 	IPv4 协议族
            addr.sin_addr.s_addr = htonl(INADDR_ANY);  // 监听所有网卡接口（WiFi 的 IP）
            addr.sin_port = htons(s_port);
            // 将 socket 绑定到 IP:端口  // 设置端口号
            if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
                LOG_NETWORK_ERROR("TCP server bind(%u) failed (errno=%d)", static_cast<unsigned int>(s_port), errno);
                close(fd);
                ok = false;
            }
            // 开始监听（等待队列最多 1 个待处理连接）
            else if (listen(fd, 1) < 0) {
                LOG_NETWORK_ERROR("TCP server listen failed (errno=%d)", errno);
                close(fd);
                ok = false;
            }
            else {
                s_listenFd = fd;  // 保存监听 socket 描述符，后续用于 accept
                LOG_NETWORK_INFO("TCP server on port %u", static_cast<unsigned int>(s_port));
            }
        }
    }
    xSemaphoreGive(s_clientMutex);  // 解锁
    return ok;
}

// TCP停止服务
void tcpStreamStop() {
    if (s_listenFd < 0 && s_clientFd < 0 && !s_clientConnected.load() && !s_stopPending.load()) {return;} // 已关停：应用网关模式下 powerPolicy 每帧调用，直接返回
    if (s_clientMutex == nullptr) {tcpStreamInit(s_port);}  // 没有锁就初始化

    // 关停全程持锁：s_recvBuffer 等解析状态正被泵任务使用，锁外清理会堆损坏。
    // 拿锁失败只置挂起标志，由泵任务在 tcpStreamReceive 入口收尾（深睡场景
    // 泵已退出且锁空闲，正常能拿到锁）。
    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(250)) != pdTRUE) {
        s_stopPending.store(true);  // 没拿到锁挂起标志
        // 即使拿不到锁也先 shutdown 套接字，强制泵任务 recv 失败退出，
        // 避免套接字泄漏到深睡
        if (s_clientFd >= 0) {shutdown(s_clientFd, SHUT_RDWR);}
        if (s_listenFd >= 0) {shutdown(s_listenFd, SHUT_RDWR);}
        LOG_NETWORK_WARN("tcpStreamStop: lock busy, deferred to pump task");
        return;
    }

    if (s_clientConnected.load() || s_clientFd >= 0) {
        LOG_NETWORK_DEBUG("Disconnecting TCP client...");
        closeClientLocked();  // 关闭客户端连接
        s_clientConnected.store(false);  // 标志
    }
    if (s_listenFd >= 0) {
        LOG_NETWORK_DEBUG("Stopping TCP server...");
        close(s_listenFd);  // 关闭监听
        s_listenFd = -1;  // 标志
    }
    cleanupStreamStateLocked();  // 重置接收缓冲区（锁内）
    s_stopPending.store(false);
    xSemaphoreGive(s_clientMutex);
}

// 尝试接受新的客户端 TCP 连接
void tcpStreamAccept()
{
    if (s_clientMutex == nullptr) {tcpStreamInit(s_port);}
    if (s_clientConnected.load()) {return;}  // 已有连接则跳过
    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(25)) != pdTRUE) {return;} // 等待拿锁

    if (!s_clientConnected.load() && s_listenFd >= 0) {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));  // 清空地址结构体
        socklen_t addrLen = sizeof(addr);
        // 从监听 socket 的等待队列取出一个待处理连接，返回新的客户端 socket fd（后续收发数据用），同时把客户端 IP:端口写入 addr（用于日志）
        const int fd = accept(s_listenFd, reinterpret_cast<struct sockaddr*>(&addr), &addrLen);
        if (fd >= 0) {
            cleanupStreamStateLocked();  // 清理上一个连接的残留状态（锁内）
            s_clientFd = fd;  // 保存新的客户端 socket fd，后续用于收发数据

            // 低延迟：非阻塞 + 关闭 Nagle
            int nb = 1;
            ioctl(s_clientFd, FIONBIO, &nb);
            int one = 1;
            setsockopt(s_clientFd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

            s_clientConnected.store(true);
            s_connectedCached = true;
            const uint32_t t = nowMs();
            s_lastConnectedCheckMs = t;
            s_lastClientActivity = t;

            LOG_NETWORK_INFO("Socket Client connected from %s:%d", inet_ntoa(addr.sin_addr), static_cast<int>(ntohs(addr.sin_port)));
        }
    }
    xSemaphoreGive(s_clientMutex);
}

// 核心函数：
// 接收 TCP 数据、粘包重组、帧分类分发、连接管理（超时/断开检测）
void tcpStreamReceive() {
    if (s_clientMutex == nullptr) {tcpStreamInit(s_port);}

    // tcpStreamStop 拿锁失败时的延迟收尾（本函数只在泵任务运行）
    if (s_stopPending.exchange(false)) {tcpStreamStop();return;}
    // 客户端没有连接就清理连接状态（s_recvBuffer 等状态需锁保护）
    if (!s_clientConnected.load()) {
        if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            cleanupStreamStateLocked();
            xSemaphoreGive(s_clientMutex);
        }
        return;
    }

    bool connectedNow = false;  // 本轮连接是否活着（局部，每轮重算）
    int availableNow = 0;       // 可以读取的字节数
    uint32_t t = 0;             // 本轮的当前时刻
    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(25)) == pdTRUE) {  //上锁
        t = nowMs();
        connectedNow = checkClientConnectedLocked(t);  // 判断连接是否存活（含宽限期和限频探测）
        // 连接标志还在才查可读字节
        if (s_clientConnected.load()) {availableNow = peekAvailableLocked();} // 查可读字节数

        // 某些场景底层存活探测会短暂抖动为 false，但缓冲区仍有数据可读，
        // 探测说"断了"但缓冲区有数据 → 数据在就不可能断了（探测短暂抖动的假阴性）→ 修正 connectedNow = true
        // 此时不应判定断连。
        if (!connectedNow && availableNow > 0) {
            connectedNow = true;
            s_connectedCached = true;
            s_lastConnectedCheckMs = t;
        }
        xSemaphoreGive(s_clientMutex);
    } 
    else {return;}  // 无法获取锁时跳过本轮，避免与其他任务并发访问 client

    // 断开去抖：必须持续一段时间才判定为断开，避免误判导致重连风暴
    if (!connectedNow) {
        // 第一次发现断开：记时刻，先不动
        if (s_disconnectSuspectSinceMs == 0) {s_disconnectSuspectSinceMs = t;return;}
        // 还没到 1200ms：继续等
        if ((t - s_disconnectSuspectSinceMs) < kTransientDisconnectDebounceMs) {return;}
    }
    else {s_disconnectSuspectSinceMs = 0;}  // 连着：清掉疑点

    // 连接没问题
    if (connectedNow) {
        if (availableNow > 0) {  // 有数据读
            uint8_t buf[256];
            int len = 0;
            if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                // 锁内以缓存连接态为准，避免重复探测产生额外开销
                if (s_clientConnected.load()) {  // 客户端连接正常
                    len = recv(s_clientFd, buf, sizeof(buf), 0);  // 真正长度
                    if (len < 0 && (errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR)) {len = 0;} // 竞态下无新数据，按空处理
                } 
                else {len = -1;}

                if (len > 0) {
                    s_clientHasReceivedPayload = true;  // 标记收到过真数据

                    // Lazy compaction：已消费的前缀超过缓冲区一半才 erase 搬移（O(n)），否则只挪 s_recvHead 下标（O(1)）。
                    if (s_recvHead > 0 && s_recvHead >= s_recvBuffer.size() / 2) {
                        s_recvBuffer.erase(s_recvBuffer.begin(), s_recvBuffer.begin() + s_recvHead);
                        s_recvHead = 0;
                    }
                    const size_t unread = s_recvBuffer.size() - s_recvHead;  // 未读取的字节
                    // 未读字节 + 新数据 > 1024 → 缓冲区装不下 → 断开
                    if (unread + static_cast<size_t>(len) > kMaxRecvBufferSize) {
                        LOG_NETWORK_ERROR(
                            "Receive buffer overflow (incoming=%d, unread=%u, max=%u), disconnecting client.",
                            len,
                            static_cast<unsigned int>(unread),
                            static_cast<unsigned int>(kMaxRecvBufferSize));
                        cleanupStreamStateLocked();  // 清除缓冲区（锁内）
                        closeClientLocked();   // 断开客户端连接
                        s_clientConnected.store(false);
                        xSemaphoreGive(s_clientMutex);
                        return;
                    }

                    s_recvBuffer.insert(s_recvBuffer.end(), buf, buf + len);
                    s_lastClientActivity = nowMs();
                }
                else if (len < 0) {
                    // read 失败时 len 可能为负；若不处理会导致 buf + len 指针越界，
                    // 进而破坏堆/网络栈
                    LOG_NETWORK_ERROR("Socket read failed (len=%d). Disconnecting client.", len);
                    s_connectedCached = false;
                    cleanupStreamStateLocked();  // 锁内清理
                    closeClientLocked();
                    s_clientConnected.store(false);
                    xSemaphoreGive(s_clientMutex);
                    return;
                }
                xSemaphoreGive(s_clientMutex);
            } 
            else{return;}
        }

        // 解析 + 看门狗：全程持锁，防止 tcpStreamStop 在另一任务清缓冲区导致 use-after-free
        if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            // 检查接收缓冲区大小，防止内存耗尽（基于未读字节数）
            if (s_recvBuffer.size() - s_recvHead > kMaxRecvBufferSize) {
                LOG_NETWORK_ERROR("Receive buffer overflow, disconnecting client. Unread: %u",
                    static_cast<unsigned int>(s_recvBuffer.size() - s_recvHead));
                cleanupStreamStateLocked();
                xSemaphoreGive(s_clientMutex);
                return;
            }

            // 处理完整包：滑动重组（recvHead 偏移，避免 O(n) 搬移）
            // 未读字节 ≥ 3（至少要有帧头 2 字节 + 长度 1 字节）才继续解析
            while ((s_recvBuffer.size() >= s_recvHead) && (s_recvBuffer.size() - s_recvHead >= 3)) {
                // 帧头检测
                if (s_recvBuffer[s_recvHead] == 0xAA && s_recvBuffer[s_recvHead + 1] == 0x55) {
                    const uint8_t fullLen = s_recvBuffer[s_recvHead + 2]; // 取长度

                    // 防御性校验：fullLen=0/1/2 会导致不前进的循环或无意义包，命中即重同步丢弃。
                    // fullLen 是 uint8_t（最大 255），天然不超过 kMaxRecvBufferSize，无需上界校验。
                    if (fullLen < 3) {
                        LOG_NETWORK_WARN("Invalid packet length: %u. Resyncing...",
                            static_cast<unsigned int>(fullLen));
                        s_recvHead++;  // 长度非法：跳过 1 字节，重找帧头
                        continue;
                    }
                    // 完整帧到了：切出来
                    if (s_recvBuffer.size() - s_recvHead >= fullLen) {
                        std::vector<uint8_t> fullPacket(s_recvBuffer.begin() + s_recvHead,
                                                        s_recvBuffer.begin() + s_recvHead + fullLen);
                        s_recvHead += fullLen;

                        if (isHeartbeatPacket(fullPacket)) {  // 心跳帧
                            // 心跳：刷新活动时间（应答保活）并计数
                            s_lastClientActivity = nowMs();  // 心跳只刷时间，不入队
                            s_heartbeatCount++;
                            LOG_NETWORK_DEBUG("Heartbeat packet received. (count=%lu)",static_cast<unsigned long>(s_heartbeatCount));
                            continue;
                        }
                        // 蜂鸣器命令独立于显示链路：收到后立即经回调播放，不入显示缓存
                        if (handleToneCommandPacket(fullPacket)) {continue;}
                        // 以上都不是就当显示帧处理
                        if (fullPacket.size() < 5) {
                            LOG_NETWORK_WARN("Non-heartbeat packet too short (len=%u), dropped.",static_cast<unsigned int>(fullPacket.size()));
                            continue;
                        }

                        // 连续重复帧直接丢弃：对所有显示帧生效，降低无效入队/解析/差异比较
                        // 带来的 CPU 与发热
                        if (!s_lastDisplayPacket.empty()
                            && s_lastDisplayPacket.size() == fullPacket.size()
                            && memcmp(s_lastDisplayPacket.data(), fullPacket.data(), fullPacket.size()) == 0) {
                            s_duplicateDisplayPackets++;

                            const uint32_t logMs = nowMs();
                            if ((logMs - s_lastDuplicateLogMs) >= 2000) {
                                LOG_NETWORK_INFO("Dropping duplicate display frames: %u",static_cast<unsigned int>(s_duplicateDisplayPackets));
                                s_duplicateDisplayPackets = 0;
                                s_lastDuplicateLogMs = logMs;
                            }
                            continue;
                        }

                        const uint16_t frameInterval = parseFrameInterval(fullPacket);

                        // 一律入队，由显示侧消费（frameBufferEnqueue 内含准入策略：
                        // 立即帧保留最近 N 帧、超容量淘汰最旧、按最大延迟修剪过期帧）
                        s_lastDisplayPacket = fullPacket;
                        frameBufferEnqueue(fullPacket.data(), fullPacket.size(), frameInterval);
                    }
                    else {break;}// 跳出去继续等待完整包
                } 
                else {
                    // 查找下一个协议头，找到则跳过协议头之前的内容
                    size_t pos = s_recvHead + 1;
                    bool found = false;
                    while (pos + 1 < s_recvBuffer.size()) {
                        if (s_recvBuffer[pos] == 0xAA && s_recvBuffer[pos + 1] == 0x55) {
                            found = true;
                            break;
                        }
                        pos++;
                    }
                    if (found) {s_recvHead = pos;}
                    else {s_recvHead++;}
                }
            }

            // 偶尔做一次紧致化，避免 recvBuffer 长期增大/碎片化
            if (s_recvHead > 0 && (s_recvHead > 256 || s_recvHead > s_recvBuffer.size() / 2)) {
                s_recvBuffer.erase(s_recvBuffer.begin(), s_recvBuffer.begin() + s_recvHead);
                s_recvHead = 0;
            }

            // 超时断开连接（看门狗）：接通后无载荷静默 20s 踢；
            // 已收到载荷后按空闲超时踢
            // 收过数据 → 15 秒空闲断开；没收过 → 20 秒静默断开（新连接给更长时间）
            const uint32_t timeoutLimitMs = s_clientHasReceivedPayload ? kConnectTimeoutMs : kInitialClientSilentTimeoutMs;
            if (nowMs() - s_lastClientActivity > timeoutLimitMs) {
                const bool hadPayload = s_clientHasReceivedPayload;
                closeClientLocked();
                s_clientConnected.store(false);
                s_connectedCached = false;
                cleanupStreamStateLocked();
                xSemaphoreGive(s_clientMutex);
                if (hadPayload) {LOG_NETWORK_INFO("Client connection timed out.");}
                else {
                    LOG_NETWORK_INFO("Client silent after connect, closed by timeout (%u ms).",static_cast<unsigned int>(timeoutLimitMs));
                }
                return;
            }
            xSemaphoreGive(s_clientMutex);
        }
    }
    else {
        // 客户端主动断开连接（去抖到期确认）
        if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            closeClientLocked();
            s_clientConnected.store(false);
            s_connectedCached = false;
            cleanupStreamStateLocked();  // 锁内清理
            xSemaphoreGive(s_clientMutex);
        }
        LOG_NETWORK_INFO("Client disconnected.");
    }
}

// 检查TCP是否连接的状态
bool tcpStreamIsClientConnected() {return s_clientConnected.load();}

// 把物理按键事件序列化成文本消息，通过 TCP 发送给上位机（ button 组件的回调调用）
void tcpStreamSendKeyEvent(TcpKeyEvent event, const char* label)
{
    if (label == nullptr) {return;}  // 入口检查
    if (s_clientMutex == nullptr) {tcpStreamInit(s_port);}

    // 短超时拿锁，失败则丢弃本轮事件
    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(10)) != pdTRUE) {return;}
    // 发送消息
    if (s_clientConnected.load() && s_clientFd >= 0) {
        char msg[96];
        const int n = snprintf(msg, sizeof(msg), "%s:%s\n",
                               event == TcpKeyEvent::Press ? "KEY_PRESS" : "KEY_STOP",
                               label);
        if (n <= 0 || n >= static_cast<int>(sizeof(msg))) {LOG_NETWORK_WARN("Key event label too long, dropped");}  // 如果 ≥ 缓冲区大小说明被截断了——截断的消息是坏数据，宁可丢弃
        else if (send(s_clientFd, msg, static_cast<size_t>(n), 0) < 0) {LOG_NETWORK_WARN("Key event send failed (errno=%d)", errno);}  // 发送数据
    }
    xSemaphoreGive(s_clientMutex);
}

// 注册蜂鸣器回调
// 登记"收到 TONE 帧后叫谁发声"——TCP 远程控制蜂鸣器的注册入口
void tcpStreamSetToneHandler(void (*fn)(uint16_t freqHz, uint16_t durMs, uint8_t volume)) {s_toneHandler = fn;}