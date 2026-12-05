#pragma once

#include <cstdint>

// 初始化函数
void tcpStreamInit(uint16_t port = 13000);

// TCP服务启动器
bool tcpStreamStart();

// 停止TCP服务函数
void tcpStreamStop();

// 尝试 accept 新连接
void tcpStreamAccept();

// 读数据 + 粘包重组 + 心跳/TONE/显示帧分类分发
void tcpStreamReceive();

// 检查当前是否有客户端连接
bool tcpStreamIsClientConnected();

// 通过 WiFi/TCP 告诉电脑有人按了按键
enum class TcpKeyEvent : uint8_t {
    Press,   // 按下
    Release, // 松开
};

// 设备→主机（按键直播）
void tcpStreamSendKeyEvent(TcpKeyEvent event, const char* label);

// 主机→设备（远程遥控蜂鸣器）
void tcpStreamSetToneHandler(void (*fn)(uint16_t freqHz, uint16_t durMs, uint8_t volume));