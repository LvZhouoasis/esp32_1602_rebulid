#pragma once

#include <cstdint>

/**
 * @file tcp_stream.h
 * @brief TCP 推流服务器组件（lwIP socket）：单客户端、
 *        0xAA55 帧协议、粘包/半包滑动重组、心跳/TONE/显示帧分类分发、客户端看门狗。
 *
 * 帧格式：0xAA 0x55 + fullLen(1 字节) + 数据体（fullLen 含帧头 3 字节）。
 *  - 心跳帧：AA 55 04 02（刷新活动时间戳并计数）
 *  - TONE 帧：AA 55 LEN 0x20 0x02 seq freqH freqL durH durL [volume]
 *  - 显示帧：其余 >= 5 字节帧，解析 frameIntervalMs 后调用 frameBufferEnqueue
 *
 * 使用方式（accept / receive 轮询模型）：
 *  1. tcpStreamInit(port)（可选，默认 13000；可安全重复调用）
 *  2. 网络就绪后 tcpStreamStart()
 *  3. 单任务循环轮询：tcpStreamAccept() + tcpStreamReceive()
 *  4. 按键/事件任务：tcpStreamSendKeyEvent()
 *  5. 深睡前（PreSleep 钩子）：tcpStreamStop()
 *
 * 并发语义：内部持有 clientMutex；accept/stop/sendKeyEvent 可来自
 * 不同任务；tcpStreamReceive 的解析状态假定仅由一个任务驱动。
 */

/**
 * @brief 初始化内部资源（互斥锁、接收缓冲区预留）。可安全重复调用。
 * @param port 监听端口，需在 tcpStreamStart() 前调用生效（默认 13000）
 */
void tcpStreamInit(uint16_t port = 13000);

/**
 * @brief 启动 TCP 服务（socket/bind/listen，非阻塞 accept）。
 * @return 已在监听或启动成功返回 true
 */
bool tcpStreamStart();

/**
 * @brief 断开客户端并关闭监听 socket（深睡 PreSleep 钩子用）。
 *        拿不到互斥锁也会继续关停，避免深睡流程卡死。
 */
void tcpStreamStop();

/** @brief 无客户端时尝试 accept 新连接。 */
void tcpStreamAccept();

/** @brief 读数据 + 粘包重组 + 心跳/TONE/显示帧分类分发。 */
void tcpStreamReceive();

/** @brief 当前是否有客户端连接。 */
bool tcpStreamIsClientConnected();

/**
 * @brief 按键事件类型（设备→主机行文本协议）
 */
enum class TcpKeyEvent : uint8_t {
    Press,   ///< 按下 → 发送 "KEY_PRESS:<label>\n"
    Release, ///< 松开 → 发送 "KEY_STOP:<label>\n"
};

/**
 * @brief 设备→主机按键事件上报，输出格式 "KEY_PRESS:<label>\n" / "KEY_STOP:<label>\n"
 * @param event 事件类型（按下/松开）
 * @param label 按键标签（C 字符串，超长丢弃并记告警）
 */
void tcpStreamSendKeyEvent(TcpKeyEvent event, const char* label);

/**
 * @brief 注册 TONE 帧回调（不直接依赖 buzzer 组件）。
 *        f/d 校验通过后调用；包内无音量字节时 volume=50。
 */
void tcpStreamSetToneHandler(void (*fn)(uint16_t freqHz, uint16_t durMs, uint8_t volume));
