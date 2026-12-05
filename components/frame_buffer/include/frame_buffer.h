#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace FrameBufferConfig {
    constexpr uint32_t MaxLatencyMs = 1000; // 最大缓存延迟（毫秒），过期帧丢弃
    constexpr size_t   MaxCacheSize = 16; // 最大缓存帧数量
    constexpr size_t   ImmediateKeep = 3; //frameIntervalMs=0 时保留最近帧数量
}

// 帧缓存元素结构体
/*
frameIntervalMs = 50   → 每 50ms 画一帧（20 FPS）
frameIntervalMs = 100  → 每 100ms 画一帧（10 FPS）
frameIntervalMs = 0    → 立即帧！不等，马上画（"紧急通知"类）
*/
struct FramePacket {
    std::vector<uint8_t> data;   // 帧的字节内容
    uint32_t enqueueMs;  // 入队时刻（毫秒）（用来算入队等了多久）
    uint16_t frameIntervalMs; // 发送端期望的播放间隔（什么时候画）
};

// 帧入队函数
void frameBufferEnqueue(const uint8_t* data, size_t len, uint16_t frameIntervalMs);

// 尝试播放缓存帧
/* 
出队→processIncoming，帧率控制/追帧 burst(3)/
interval=0 立即帧/lastDisplayTime 累加逻辑
*/
void tryDisplayCachedFrames();

// 清空帧缓存（不回放统计）
void frameBufferClear();

// 当前待播放帧数
size_t frameBufferPending();
