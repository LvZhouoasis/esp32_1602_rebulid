#include "frame_buffer.h"

#include <atomic>
#include <deque>
#include <mutex>

#include <esp_timer.h>

#include "logger.h"
#include "protocol.h"

namespace {

// ---- 可配常量（constexpr + 命名空间：类型安全、作用域隔离）----
namespace FrameBufferConfig {
    constexpr uint32_t MaxLatencyMs = 1000;     ///< 最大缓存延迟（毫秒），过期帧丢弃
    constexpr size_t   MaxCacheSize = 16;       ///< 最大缓存帧数量
    constexpr size_t   ImmediateKeep = 3;       ///< frameIntervalMs=0 时保留最近帧数量
}

/**
 * @brief 帧缓存元素
 * @details
 * - enqueueMs: 本机入队时间戳（毫秒，用于限制真实显示延迟）
 * - frameIntervalMs: 发送端期望的帧间隔（用于播放节流）
 */
struct FramePacket {
    std::vector<uint8_t> data;
    uint32_t enqueueMs;
    uint16_t frameIntervalMs;
};

// ==============================
// T2→T4 端到端延迟统计
//   T2 = 帧入队时刻 (enqueueMs，毫秒)
//   T3 = processIncoming 开始 (esp_timer_get_time，微秒)
//   T4 = processIncoming 返回，即 LCD GPIO 写完
// ==============================
uint32_t s_latFrames    = 0;
uint64_t s_latQueueUs   = 0;   // 累计的排队延迟 (T2→T3)，微秒
uint64_t s_latRenderUs  = 0;   // 累计的渲染延迟 (T3→T4)，微秒
uint32_t s_latMaxTotalUs = 0;  // 最大端到端延迟 (T2→T4)

constexpr uint32_t kLatencyLogInterval = 300; // 每 300 帧输出一次汇总

// 每秒 FPS/dropRate 统计
unsigned int s_frameCount = 0;
uint32_t s_lastStatsMs = 0;
uint32_t s_lastEnqueued = 0;
uint32_t s_lastDropped = 0;

std::deque<FramePacket> s_frameCache;
uint32_t s_lastDisplayTime = 0;  // 上一帧显示时间戳
bool s_isDisplayingCache = false;

std::atomic<uint32_t> s_framesEnqueued{0};
std::atomic<uint32_t> s_framesDropped{0};

// 帧队列互斥：主体仍是单任务消费，但深睡钩子（其他任务上下文）会经
// tcpStreamStop → frameBufferClear 触碰队列，上锁兜底竞态。
std::mutex s_cacheMutex;

uint32_t nowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void _updateFpsStats(uint8_t updatedCells) {
    const uint32_t now = nowMs();
    if (s_lastStatsMs == 0) {
        s_lastStatsMs = now;
        s_lastEnqueued = s_framesEnqueued;
        s_lastDropped = s_framesDropped;
    }

    // 统计输出：基于“实际发生 LCD 写入”的帧
    if (updatedCells > 0) {
        s_frameCount++;
    }

    const uint32_t elapsed = now - s_lastStatsMs;
    if (elapsed >= 1000) {
        const uint32_t enqueuedNow = s_framesEnqueued;
        const uint32_t droppedNow = s_framesDropped;

        const uint32_t enqDelta = enqueuedNow - s_lastEnqueued;
        const uint32_t dropDelta = droppedNow - s_lastDropped;
        const uint32_t recvDelta = enqDelta + dropDelta;

        const float currentFPS = (elapsed > 0) ? (s_frameCount * 1000.0f / elapsed) : 0.0f;
        const float dropRate = (recvDelta > 0) ? (100.0f * static_cast<float>(dropDelta) / static_cast<float>(recvDelta)) : 0.0f;

        LOG_DISPLAY_INFO("FPS=%.1f, dropped=%u, dropRate=%.1f%% (recv=%u)",
            currentFPS,
            static_cast<unsigned int>(dropDelta),
            dropRate,
            static_cast<unsigned int>(recvDelta));

        s_frameCount = 0;
        s_lastStatsMs = now;
        s_lastEnqueued = enqueuedNow;
        s_lastDropped = droppedNow;
    }
}

void _measureAndDisplay(const FramePacket& pkt) {
    const uint32_t now = nowMs();
    const uint32_t queueMs = (uint32_t)(now - pkt.enqueueMs);

    const int64_t t3 = esp_timer_get_time();
    const uint8_t updatedCells = processIncoming(pkt.data.data(), pkt.data.size());
    const int64_t t4 = esp_timer_get_time();

    _updateFpsStats(updatedCells);

    const uint32_t renderUs  = static_cast<uint32_t>(t4 - t3);
    const uint32_t totalUs   = queueMs * 1000u + renderUs;

    s_latQueueUs  += queueMs * 1000u;
    s_latRenderUs += renderUs;
    if (totalUs > s_latMaxTotalUs) s_latMaxTotalUs = totalUs;
    ++s_latFrames;

    if (s_latFrames % kLatencyLogInterval == 0) {
        const uint32_t avgQueueUs  = static_cast<uint32_t>(s_latQueueUs  / s_latFrames);
        const uint32_t avgRenderUs = static_cast<uint32_t>(s_latRenderUs / s_latFrames);
        const uint32_t avgTotalUs  = avgQueueUs + avgRenderUs;
        LOG_DISPLAY_INFO(
            "latency[%lu frames] queue_avg=%lu us  render_avg=%lu us  total_avg=%lu us  total_max=%lu us",
            (unsigned long)s_latFrames,
            (unsigned long)avgQueueUs,
            (unsigned long)avgRenderUs,
            (unsigned long)avgTotalUs,
            (unsigned long)s_latMaxTotalUs
        );
    }
}

} // namespace

void frameBufferEnqueue(const uint8_t* data, size_t len, uint16_t frameIntervalMs) {
    std::lock_guard<std::mutex> lock(s_cacheMutex);
    const uint32_t now = nowMs();
    uint32_t droppedByReplace = 0;

    // 立即帧（interval=0）只保留最近 N 帧，既控制延迟也给显示侧留出小幅追帧空间
    if (frameIntervalMs == 0) {
        while (!s_frameCache.empty() && s_frameCache.size() >= FrameBufferConfig::ImmediateKeep) {
            s_frameCache.pop_front();
            droppedByReplace++;
        }
    }

    if (s_frameCache.size() >= FrameBufferConfig::MaxCacheSize && !s_frameCache.empty()) {
        s_frameCache.pop_front();
        droppedByReplace++;
    }

    s_frameCache.push_back(FramePacket{std::vector<uint8_t>(data, data + len), now, frameIntervalMs});

    // 按真实最大允许延迟修剪（可能一次丢多帧）
    uint32_t droppedByPolicy = 0;
    while (!s_frameCache.empty()) {
        const bool tooMany = s_frameCache.size() > FrameBufferConfig::MaxCacheSize;
        const bool tooOld = (uint32_t)(now - s_frameCache.front().enqueueMs) > FrameBufferConfig::MaxLatencyMs;
        if (!tooMany && !tooOld) {
            break;
        }
        s_frameCache.pop_front();
        droppedByPolicy++;
    }

    s_framesEnqueued++;
    s_framesDropped += droppedByReplace + droppedByPolicy;
}

// 播放缓存内容
void tryDisplayCachedFrames() {
    std::lock_guard<std::mutex> lock(s_cacheMutex);
    if (s_frameCache.empty()) {
        s_isDisplayingCache = false;
        return;
    }

    uint32_t now = nowMs();

    // 丢弃过期帧（仅 MAX_LATENCY_MS 一道防线，不再按队列深度跳帧）
    while (!s_frameCache.empty() && (uint32_t)(now - s_frameCache.front().enqueueMs) > FrameBufferConfig::MaxLatencyMs) {
        s_frameCache.pop_front();
        s_framesDropped++;
    }
    if (s_frameCache.empty()) {
        s_isDisplayingCache = false;
        return;
    }

    // 立即显示第一帧（首次触发播放）
    if (!s_isDisplayingCache) {
        s_isDisplayingCache = true;
        s_lastDisplayTime = now;
        _measureAndDisplay(s_frameCache.front());
        LOG_DISPLAY_VERBOSE("display buffer (first)");
        s_frameCache.pop_front();
        return;
    }

    // 匹配帧率：当播放落后时，小批量追帧以提升实际显示FPS，降低实时替换丢帧。
    constexpr uint8_t kMaxBurstPerTick = 3;
    uint8_t displayedThisTick = 0;

    while (!s_frameCache.empty() && displayedThisTick < kMaxBurstPerTick) {
        const uint16_t interval = s_frameCache.front().frameIntervalMs;

        // 立即帧（interval=0）在入队侧已做“只保留最新N帧”，这里每轮仅显示一帧避免占满CPU。
        if (interval == 0) {
            s_lastDisplayTime = now;
            _measureAndDisplay(s_frameCache.front());
            s_frameCache.pop_front();
            displayedThisTick++;
            break;
        }

        if ((uint32_t)(now - s_lastDisplayTime) < interval) {
            break;
        }

        s_lastDisplayTime += interval; // 累加而非赋值 now，避免吞帧后的连续加速
        // 若落差超过 2 帧说明卡帧较久，直接对齐 now 防止追帧风暴
        if ((uint32_t)(now - s_lastDisplayTime) > (uint32_t)(interval * 2)) {
            s_lastDisplayTime = now;
        }

        _measureAndDisplay(s_frameCache.front());
        s_frameCache.pop_front();
        displayedThisTick++;

        // 刷新当前时刻，避免连续渲染时使用过旧的时间戳。
        now = nowMs();
    }

    if (displayedThisTick > 1) {
        LOG_DISPLAY_VERBOSE("display buffer (burst=%u)", static_cast<unsigned int>(displayedThisTick));
    } else if (displayedThisTick == 1) {
        LOG_DISPLAY_VERBOSE("display buffer (interval)");
    }

    // 如果播放完了,清除播放状态
    if (s_frameCache.empty()) {
        s_isDisplayingCache = false;
    }
}

void frameBufferClear() {
    std::lock_guard<std::mutex> lock(s_cacheMutex);
    s_frameCache.clear();
    s_isDisplayingCache = false;
    s_lastDisplayTime = 0;
}

size_t frameBufferPending() {
    std::lock_guard<std::mutex> lock(s_cacheMutex);
    return s_frameCache.size();
}
