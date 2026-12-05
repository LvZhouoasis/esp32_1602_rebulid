#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

/**
 * @file frame_buffer.h
 * @brief 帧缓存播放组件：入队/节流播放/延迟统计，网络层(T5)与显示侧的缓冲带。
 */

/**
 * @brief 帧入队（T5 网络层调用）：带准入策略——立即帧保留最近 N 帧、
 *        超 MAX_CACHE_SIZE 淘汰最旧、入队后按 MAX_LATENCY_MS 修剪过期帧
 */
void frameBufferEnqueue(const uint8_t* data, size_t len, uint16_t frameIntervalMs);

/**
 * @brief 尝试播放缓存帧：出队→processIncoming，帧率控制/追帧 burst(3)/
 *        interval=0 立即帧/lastDisplayTime 累加逻辑
 */
void tryDisplayCachedFrames();

/** @brief 清空帧缓存（不回放统计） */
void frameBufferClear();

/** @brief 当前待播放帧数 */
size_t frameBufferPending();
