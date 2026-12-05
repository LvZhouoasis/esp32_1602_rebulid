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

// ==============================
// 常量
// ==============================
constexpr size_t   kMaxRecvBufferSize             = 1024;   // 最大接收缓冲区（未读字节数）
constexpr uint32_t kConnectTimeoutMs              = 15000;  // 已收到载荷后的空闲超时
constexpr uint32_t kInitialClientSilentTimeoutMs  = 20000;  // 接通后无载荷静默超时
constexpr uint32_t kPostAcceptConnectedGraceMs    = 1200;   // 新连接宽限（防误判秒断）
constexpr uint32_t kTransientDisconnectDebounceMs = 1200;   // 断开抖动去重
constexpr uint32_t kConnectedCheckIntervalMs      = 200;    // 底层连接探测限频
constexpr uint8_t  kDefaultToneVolume             = 50;     // TONE 无音量字节时的默认音量

using ToneHandler = void (*)(uint16_t freqHz, uint16_t durMs, uint8_t volume);

// ==============================
// 模块状态
// ==============================
uint16_t s_port       = 13000;
int      s_listenFd   = -1;
int      s_clientFd   = -1;
std::atomic<bool> s_clientConnected{false};
std::atomic<bool> s_stopPending{false};
SemaphoreHandle_t s_clientMutex = nullptr;

ToneHandler s_toneHandler = nullptr;

// 接收重组：recvHead 为未消费数据起始偏移，避免频繁 erase() 的 O(n) 搬移
std::vector<uint8_t> s_recvBuffer;
size_t s_recvHead = 0;

// 重复显示帧去重
std::vector<uint8_t> s_lastDisplayPacket;
uint32_t s_duplicateDisplayPackets = 0;
uint32_t s_lastDuplicateLogMs = 0;

// 客户端看门狗状态
uint32_t s_lastClientActivity = 0;
bool     s_clientHasReceivedPayload = false;
bool     s_connectedCached = false;
uint32_t s_lastConnectedCheckMs = 0;
uint32_t s_disconnectSuspectSinceMs = 0;

// 心跳计数
uint32_t s_heartbeatCount = 0;

uint32_t nowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

// RAII mutex guard with timeout; owns() reports whether the lock was taken.
class MutexGuard {
public:
    MutexGuard(SemaphoreHandle_t mutex, TickType_t timeout)
        : m_mutex(mutex),
          m_owned(mutex != nullptr && xSemaphoreTake(mutex, timeout) == pdTRUE) {}
    ~MutexGuard() {
        if (m_owned) {
            xSemaphoreGive(m_mutex);
        }
    }
    bool owns() const { return m_owned; }
    MutexGuard(const MutexGuard&) = delete;
    MutexGuard& operator=(const MutexGuard&) = delete;

private:
    SemaphoreHandle_t m_mutex;
    bool m_owned;
};

// ==============================
// 帧解析/分类
// ==============================

// 解析帧率：packet[3..4] 大端
uint16_t parseFrameInterval(const std::vector<uint8_t>& packet) {
    if (packet.size() < 5) return 0;
    return static_cast<uint16_t>((uint16_t(packet[3]) << 8) | uint16_t(packet[4]));
}

bool isHeartbeatPacket(const std::vector<uint8_t>& packet) {
    return packet.size() == 4 &&
           packet[0] == 0xAA &&
           packet[1] == 0x55 &&
           packet[2] == 0x04 &&
           packet[3] == 0x02;
}

// V2 TONE 命令包：[AA][55][LEN][0x20][0x02][seq][freqH][freqL][durH][durL][optional volume]
bool isToneCommandPacket(const std::vector<uint8_t>& packet) {
    if (packet.size() != 10 && packet.size() != 11) return false;
    if (packet[0] != 0xAA || packet[1] != 0x55) return false;
    if (packet[2] != packet.size()) return false;  // LEN 字节须与实际长度一致，防显示帧被误吞
    if (packet[3] != 0x20 || packet[4] != 0x02) return false;
    return true;
}

bool handleToneCommandPacket(const std::vector<uint8_t>& packet) {
    if (!isToneCommandPacket(packet)) {
        return false;
    }

    // 兼容 10 字节（无音量）和 11 字节（带音量）
    if (packet.size() != 10 && packet.size() != 11) {
        LOG_NETWORK_WARN("Invalid TONE packet length: %u", static_cast<unsigned int>(packet.size()));
        return true;
    }

    const uint16_t frequency = static_cast<uint16_t>((uint16_t(packet[6]) << 8) | uint16_t(packet[7]));
    const uint16_t duration  = static_cast<uint16_t>((uint16_t(packet[8]) << 8) | uint16_t(packet[9]));
    uint8_t volume = kDefaultToneVolume;
    if (packet.size() == 11) {
        const uint8_t v = packet[10];
        volume = (v > 100) ? 100 : v;
    }

    if (frequency == 0 || duration == 0) {
        LOG_NETWORK_WARN("Ignore TONE packet with invalid params: f=%u, d=%u",
            static_cast<unsigned int>(frequency),
            static_cast<unsigned int>(duration));
        return true;
    }

    if (s_toneHandler != nullptr) {
        s_toneHandler(frequency, duration, volume);
        LOG_NETWORK_DEBUG("TONE cmd: f=%uHz d=%ums v=%u",
            static_cast<unsigned int>(frequency),
            static_cast<unsigned int>(duration),
            static_cast<unsigned int>(volume));
    } else {
        LOG_NETWORK_WARN("TONE packet dropped: no tone handler registered");
    }
    return true;
}

// ==============================
// 内部工具
// ==============================

// 探测底层连接存活：
// MSG_PEEK >0 有数据 / ==0 对端 FIN / <0 且 EWOULDBLOCK 无数据但存活
bool probeAliveLocked() {
    if (s_clientFd < 0) return false;
    uint8_t b = 0;
    const int r = recv(s_clientFd, &b, 1, MSG_PEEK);
    if (r > 0) return true;
    if (r == 0) return false;
    if (errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR) return true;
    return false;
}

// 可读字节数（CONFIG_LWIP_SO_RCVBUF 未开故不用 FIONREAD）
int peekAvailableLocked() {
    if (s_clientFd < 0) return 0;
    uint8_t tmp[256];
    const int r = recv(s_clientFd, tmp, sizeof(tmp), MSG_PEEK);
    return (r > 0) ? r : 0;
}

void closeClientLocked() {
    if (s_clientFd >= 0) {
        close(s_clientFd);
        s_clientFd = -1;
    }
}

void cleanupStreamState() {
    s_recvBuffer.clear();
    s_recvHead = 0;
    frameBufferClear();
    s_lastDisplayPacket.clear();
    s_clientHasReceivedPayload = false;
    s_connectedCached = false;
    s_lastConnectedCheckMs = 0;
    s_disconnectSuspectSinceMs = 0;
}

// 连接判定：
// 新连接 1200ms 宽限期内按已连接处理；之后限频探测底层连接
bool checkClientConnectedLocked(uint32_t t) {
    if (!s_clientConnected.load()) {
        s_connectedCached = false;
        return false;
    }

    if (!s_clientHasReceivedPayload
        && (t - s_lastClientActivity) < kPostAcceptConnectedGraceMs) {
        s_connectedCached = true;
        return true;
    }

    if (!s_connectedCached || (t - s_lastConnectedCheckMs) >= kConnectedCheckIntervalMs) {
        s_connectedCached = probeAliveLocked();
        s_lastConnectedCheckMs = t;
    }
    return s_connectedCached;
}

// ==============================
// tcpStreamReceive 内部步骤（拆分自原超长函数，逻辑保持不变）
// ==============================

// 共享断开/清理路径（收拢原先 4 处重复的 close+cleanup 块）：
// 关闭客户端、复位连接状态；reason 非空时额外打印 INFO 日志
void tcpDisconnectClient(const char* reason) {
    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        closeClientLocked();
        s_clientConnected.store(false);
        s_connectedCached = false;
        cleanupStreamState();
        xSemaphoreGive(s_clientMutex);
    }
    if (reason != nullptr) {
        LOG_NETWORK_INFO("%s", reason);
    }
}

// 连接状态探测与可读字节数检测（须持 s_clientMutex 调用）
// 返回当前毫秒时间；connectedNow / availableNow 为输出参数
uint32_t tcpProbeClientStateLocked(bool& connectedNow, int& availableNow) {
    const uint32_t t = nowMs();
    connectedNow = checkClientConnectedLocked(t);
    availableNow = 0;
    if (s_clientConnected.load()) {
        availableNow = peekAvailableLocked();
    }

    // 某些场景底层存活探测会短暂抖动为 false，但缓冲区仍有数据可读，
    // 此时不应判定断连。
    if (!connectedNow && availableNow > 0) {
        connectedNow = true;
        s_connectedCached = true;
        s_lastConnectedCheckMs = t;
    }
    return t;
}

// 断开去抖：必须持续一段时间才判定为断开，避免误判导致重连风暴
// 返回 true 继续后续处理；false 表示本轮提前返回
bool tcpApplyDisconnectDebounce(uint32_t t, bool connectedNow) {
    if (!connectedNow) {
        if (s_disconnectSuspectSinceMs == 0) {
            s_disconnectSuspectSinceMs = t;
            return false;
        }
        if ((t - s_disconnectSuspectSinceMs) < kTransientDisconnectDebounceMs) {
            return false;
        }
    } else {
        s_disconnectSuspectSinceMs = 0;
    }
    return true;
}

// recv 数据入缓冲区：惰性紧致化、溢出与错误处理
// 返回 true 继续后续处理；false 表示本轮提前返回（含断开路径）
bool tcpRecvAppendToBuffer(int availableNow) {
    if (availableNow > 0) {
        uint8_t buf[256];
        int len = 0;
        if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            // 锁内以缓存连接态为准，避免重复探测产生额外开销
            if (s_clientConnected.load()) {
                len = recv(s_clientFd, buf, sizeof(buf), 0);
                if (len < 0 && (errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR)) {
                    len = 0;  // 竞态下无新数据，按空处理
                }
            } else {
                len = -1;
            }
            xSemaphoreGive(s_clientMutex);
        } else {
            return false;
        }

        if (len > 0) {
            s_clientHasReceivedPayload = true;

            // Lazy compaction: erase dead prefix only when it occupies half the buffer,
            // amortising the O(n) memmove; overflow check always uses actual unread bytes.
            if (s_recvHead > 0 && s_recvHead >= s_recvBuffer.size() / 2) {
                s_recvBuffer.erase(s_recvBuffer.begin(), s_recvBuffer.begin() + s_recvHead);
                s_recvHead = 0;
            }
            const size_t unread = s_recvBuffer.size() - s_recvHead;
            if (unread + static_cast<size_t>(len) > kMaxRecvBufferSize) {
                LOG_NETWORK_ERROR(
                    "Receive buffer overflow (incoming=%d, unread=%u, max=%u), disconnecting client.",
                    len,
                    static_cast<unsigned int>(unread),
                    static_cast<unsigned int>(kMaxRecvBufferSize));
                tcpDisconnectClient(nullptr);
                return false;
            }

            s_recvBuffer.insert(s_recvBuffer.end(), buf, buf + len);
            s_lastClientActivity = nowMs();
        } else if (len < 0) {
            // read 失败时 len 可能为负；若不处理会导致 buf + len 指针越界，
            // 进而破坏堆/网络栈
            LOG_NETWORK_ERROR("Socket read failed (len=%d). Disconnecting client.", len);
            s_connectedCached = false;
            tcpDisconnectClient(nullptr);
            return false;
        }
    }

    // 检查接收缓冲区大小，防止内存耗尽（基于未读字节数）
    if (s_recvBuffer.size() - s_recvHead > kMaxRecvBufferSize) {
        LOG_NETWORK_ERROR("Receive buffer overflow, disconnecting client. Unread: %u",
            static_cast<unsigned int>(s_recvBuffer.size() - s_recvHead));
        cleanupStreamState();
        return false;
    }
    return true;
}

// 处理完整包：滑动重组（recvHead 偏移，避免 O(n) 搬移）
void tcpProcessRecvPackets() {
    MutexGuard lk(s_clientMutex, pdMS_TO_TICKS(50));
    if (!lk.owns()) return;
    while ((s_recvBuffer.size() >= s_recvHead) && (s_recvBuffer.size() - s_recvHead >= 3)) {
        if (s_recvBuffer[s_recvHead] == 0xAA && s_recvBuffer[s_recvHead + 1] == 0x55) {
            const uint8_t fullLen = s_recvBuffer[s_recvHead + 2];

            // 防御性校验：fullLen=0/1/2 会导致不前进的循环或无意义包；
            // 也避免异常大长度。命中即重同步丢弃。
            if (fullLen < 3 || static_cast<size_t>(fullLen) > kMaxRecvBufferSize) {
                LOG_NETWORK_WARN("Invalid packet length: %u. Resyncing...",
                    static_cast<unsigned int>(fullLen));
                s_recvHead++;
                continue;
            }

            if (s_recvBuffer.size() - s_recvHead >= fullLen) {
                std::vector<uint8_t> fullPacket(s_recvBuffer.begin() + s_recvHead,
                                                s_recvBuffer.begin() + s_recvHead + fullLen);
                s_recvHead += fullLen;

                if (isHeartbeatPacket(fullPacket)) {
                    // 心跳：刷新活动时间（应答保活）并计数
                    s_lastClientActivity = nowMs();
                    s_heartbeatCount++;
                    LOG_NETWORK_DEBUG("Heartbeat packet received. (count=%lu)",
                        static_cast<unsigned long>(s_heartbeatCount));
                    continue;
                }

                // 蜂鸣器命令独立于显示链路：收到后立即经回调播放，不入显示缓存
                if (handleToneCommandPacket(fullPacket)) {
                    continue;
                }

                if (fullPacket.size() < 5) {
                    LOG_NETWORK_WARN("Non-heartbeat packet too short (len=%u), dropped.",
                        static_cast<unsigned int>(fullPacket.size()));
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
                        LOG_NETWORK_INFO("Dropping duplicate display frames: %u",
                            static_cast<unsigned int>(s_duplicateDisplayPackets));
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
            } else {
                break;  // 跳出去继续等待完整包
            }
        } else {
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
            if (found) {
                s_recvHead = pos;
            } else {
                s_recvHead++;
            }
        }
    }

    // 偶尔做一次紧致化，避免 recvBuffer 长期增大/碎片化
    if (s_recvHead > 0 && (s_recvHead > 256 || s_recvHead > s_recvBuffer.size() / 2)) {
        s_recvBuffer.erase(s_recvBuffer.begin(), s_recvBuffer.begin() + s_recvHead);
        s_recvHead = 0;
    }
}

// 超时断开连接（看门狗）：接通后无载荷静默 20s 踢；
// 已收到载荷后按空闲超时踢
// t 必须是本轮处理之后的当前时刻（调用方传入 nowMs()），
// 不可传入探测阶段旧值，否则本轮已刷新 s_lastClientActivity 时无符号减法会下溢
void tcpEnforceIdleTimeout(uint32_t t) {
    const uint32_t timeoutLimitMs =
        s_clientHasReceivedPayload ? kConnectTimeoutMs : kInitialClientSilentTimeoutMs;
    if (t - s_lastClientActivity > timeoutLimitMs) {
        const bool hadPayload = s_clientHasReceivedPayload;
        if (hadPayload) {
            tcpDisconnectClient("Client connection timed out.");
        } else {
            char reason[96];
            snprintf(reason, sizeof(reason),
                "Client silent after connect, closed by timeout (%u ms).",
                static_cast<unsigned int>(timeoutLimitMs));
            tcpDisconnectClient(reason);
        }
    }
}

} // namespace

// ==============================
// 公共 API
// ==============================

void tcpStreamInit(uint16_t port) {
    s_port = port;

    if (s_clientMutex == nullptr) {
        s_clientMutex = xSemaphoreCreateMutex();
    }

    // 预留容量，减少运行时反复扩容/搬移
    if (s_recvBuffer.capacity() < kMaxRecvBufferSize) {
        s_recvBuffer.reserve(kMaxRecvBufferSize);
    }
}

bool tcpStreamStart() {
    if (s_listenFd >= 0) {
        return true;  // 已在监听：powerPolicy 每帧调用，避免无谓抢锁
    }
    if (s_clientMutex == nullptr) {
        tcpStreamInit(s_port);
    }

    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        LOG_NETWORK_WARN("tcpStreamStart: mutex timeout");
        return false;
    }

    bool ok = true;
    if (s_listenFd < 0) {
        const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0) {
            LOG_NETWORK_ERROR("TCP server socket() failed (errno=%d)", errno);
            ok = false;
        } else {
            int one = 1;
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            int nb = 1;
            ioctl(fd, FIONBIO, &nb);

            struct sockaddr_in addr;
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
            addr.sin_port = htons(s_port);

            if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
                LOG_NETWORK_ERROR("TCP server bind(%u) failed (errno=%d)",
                    static_cast<unsigned int>(s_port), errno);
                close(fd);
                ok = false;
            } else if (listen(fd, 1) < 0) {
                LOG_NETWORK_ERROR("TCP server listen failed (errno=%d)", errno);
                close(fd);
                ok = false;
            } else {
                s_listenFd = fd;
                LOG_NETWORK_INFO("TCP server on port %u", static_cast<unsigned int>(s_port));
            }
        }
    }
    xSemaphoreGive(s_clientMutex);
    return ok;
}

void tcpStreamStop() {
    if (s_listenFd < 0 && s_clientFd < 0 && !s_clientConnected.load() && !s_stopPending.load()) {
        return;  // 已关停：应用网关模式下 powerPolicy 每帧调用，直接返回
    }
    if (s_clientMutex == nullptr) {
        tcpStreamInit(s_port);
    }

    // 关停全程持锁：s_recvBuffer 等解析状态正被泵任务使用，锁外清理会堆损坏。
    // 拿锁失败只置挂起标志，由泵任务在 tcpStreamReceive 入口收尾（深睡场景
    // 泵已退出且锁空闲，正常能拿到锁）。
    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(250)) != pdTRUE) {
        s_stopPending.store(true);
        LOG_NETWORK_WARN("tcpStreamStop: lock busy, deferred to pump task");
        return;
    }

    if (s_clientConnected.load() || s_clientFd >= 0) {
        LOG_NETWORK_DEBUG("Disconnecting TCP client...");
        closeClientLocked();
        s_clientConnected.store(false);
    }

    if (s_listenFd >= 0) {
        LOG_NETWORK_DEBUG("Stopping TCP server...");
        close(s_listenFd);
        s_listenFd = -1;
    }

    cleanupStreamState();
    s_stopPending.store(false);
    xSemaphoreGive(s_clientMutex);
}

void tcpStreamAccept() {
    if (s_clientMutex == nullptr) {
        tcpStreamInit(s_port);
    }

    if (s_clientConnected.load()) {
        return;
    }

    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(25)) != pdTRUE) {
        return;
    }

    if (!s_clientConnected.load() && s_listenFd >= 0) {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        socklen_t addrLen = sizeof(addr);
        const int fd = accept(s_listenFd, reinterpret_cast<struct sockaddr*>(&addr), &addrLen);
        if (fd >= 0) {
            cleanupStreamState();
            s_clientFd = fd;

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

            LOG_NETWORK_INFO("Socket Client connected from %s:%d",
                inet_ntoa(addr.sin_addr),
                static_cast<int>(ntohs(addr.sin_port)));
        }
    }
    xSemaphoreGive(s_clientMutex);
}

void tcpStreamReceive() {
    if (s_clientMutex == nullptr) {
        tcpStreamInit(s_port);
    }

    // tcpStreamStop 拿锁失败时的延迟收尾（本函数只在泵任务运行）
    if (s_stopPending.exchange(false)) {
        tcpStreamStop();
        return;
    }

    if (!s_clientConnected.load()) {
        cleanupStreamState();
        return;
    }

    bool connectedNow = false;
    int availableNow = 0;
    uint32_t t = 0;
    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(25)) == pdTRUE) {
        t = tcpProbeClientStateLocked(connectedNow, availableNow);
        xSemaphoreGive(s_clientMutex);
    } else {
        // 无法获取锁时跳过本轮，避免与其他任务并发访问 client
        return;
    }

    if (!tcpApplyDisconnectDebounce(t, connectedNow)) {
        return;
    }

    if (connectedNow) {
        if (!tcpRecvAppendToBuffer(availableNow)) {
            return;
        }
        tcpProcessRecvPackets();
        tcpEnforceIdleTimeout(nowMs());
    } else {
        // 客户端主动断开连接（去抖到期确认）
        tcpDisconnectClient("Client disconnected.");
    }
}

bool tcpStreamIsClientConnected() {
    return s_clientConnected.load();
}

void tcpStreamSendKeyEvent(TcpKeyEvent event, const char* label) {
    if (label == nullptr) {
        return;
    }
    if (s_clientMutex == nullptr) {
        tcpStreamInit(s_port);
    }

    // 短超时拿锁，失败则丢弃本轮事件
    if (xSemaphoreTake(s_clientMutex, pdMS_TO_TICKS(10)) != pdTRUE) {
        return;
    }
    if (s_clientConnected.load() && s_clientFd >= 0) {
        char msg[96];
        const int n = snprintf(msg, sizeof(msg), "%s:%s\n",
                               event == TcpKeyEvent::Press ? "KEY_PRESS" : "KEY_STOP",
                               label);
        if (n <= 0 || n >= static_cast<int>(sizeof(msg))) {
            LOG_NETWORK_WARN("Key event label too long, dropped");
        } else if (send(s_clientFd, msg, static_cast<size_t>(n), 0) < 0) {
            LOG_NETWORK_WARN("Key event send failed (errno=%d)", errno);
        }
    }
    xSemaphoreGive(s_clientMutex);
}

void tcpStreamSetToneHandler(void (*fn)(uint16_t freqHz, uint16_t durMs, uint8_t volume)) {
    s_toneHandler = fn;
}
