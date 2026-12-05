#include "frame_buffer.h"

#include <atomic>
#include <deque>
#include <mutex>

#include <esp_timer.h>

#include "logger.h"
#include "protocol.h"

namespace {

// 延迟统计的计数器——量化"从收到帧到画上屏"要多久
uint32_t s_latFrames     = 0;   // 统计了几帧
uint64_t s_latQueueUs    = 0;   // 累计的排队延迟 (T2→T3)，微秒（帧在队列里等了多久）
uint64_t s_latRenderUs   = 0;   // 累计的渲染延迟 (T3→T4)，微秒（LCD 画一帧要多久）
uint32_t s_latMaxTotalUs = 0;   // 最大端到端延迟 (T2→T4)（最坏情况有多慢）

constexpr uint32_t kLatencyLogInterval = 300; // 每 300 帧输出一次延迟汇总（日志输出节流阀）

// FPS（帧率）统计的计数器
// 每秒输出一次: FPS = 本秒画的帧数 / 时间
//              丢帧率 = 丢弃增量 / (入队增量 + 丢弃增量)
unsigned int s_frameCount = 0;  // 本秒内实际画了几帧（每秒清零重数）
uint32_t s_lastStatsMs = 0;     // 上次统计时间（毫秒）（算"过了一秒没"）
uint32_t s_lastEnqueued = 0;    // 上次的累计入队数（算增量用）
uint32_t s_lastDropped = 0;     // 上次的累计丢弃数（算增量用）

// 帧队列本体 + 播放状态
std::deque<FramePacket> s_frameCache;  // 帧队列全局变量
uint32_t s_lastDisplayTime = 0;  // 上一帧显示时间戳
bool s_isDisplayingCache = false;  // 是否正在播放的标志

// 全局统计计数器
std::atomic<uint32_t> s_framesEnqueued{0}; // 累计入队了几帧（从开机到现在）
std::atomic<uint32_t> s_framesDropped{0};  // 累计丢弃了几帧（过期/超容量被扔的）

// 互斥锁
std::mutex s_cacheMutex;

// 获取当前时间（毫秒）
uint32_t nowMs() {return static_cast<uint32_t>(esp_timer_get_time() / 1000);}

// 每秒输出一次 FPS 和丢帧率的统计函数(逻辑 = "数帧 → 到点 → 算账 → 清零重来")
void _updateFpsStats(uint8_t updatedCells) 
{
    const uint32_t now = nowMs();  // 获取当前时间，毫秒
    if (s_lastStatsMs == 0) {  // 从未统计过（记住当前时刻和当前入队/丢弃数）
        s_lastStatsMs = now;
        s_lastEnqueued = s_framesEnqueued;
        s_lastDropped = s_framesDropped;
    }

    // 统计输出：基于“实际发生 LCD 写入”的帧
    // updatedCells是差分渲染返回的结果（有多少个格子被重新渲染）
    if (updatedCells > 0) {s_frameCount++;}  // 本帧真画了东西就加一次帧的次数

    const uint32_t elapsed = now - s_lastStatsMs; // 过了多久
    if (elapsed >= 1000) {  // 过了一秒才输出
        const uint32_t enqueuedNow = s_framesEnqueued;  // 当前入队数
        const uint32_t droppedNow = s_framesDropped;    // 当前丢弃数

        const uint32_t enqDelta = enqueuedNow - s_lastEnqueued;  // 这秒入了几帧（入队总数 - 上次入队数）
        const uint32_t dropDelta = droppedNow - s_lastDropped;  // 这秒丢了几帧（丢弃总数 - 上次丢弃数）
        const uint32_t recvDelta = enqDelta + dropDelta;  // 这秒总共收到几帧（入队增量 + 丢弃增量）

        const float currentFPS = (elapsed > 0) ? (s_frameCount * 1000.0f / elapsed) : 0.0f;  // 计算 FPS
        const float dropRate = (recvDelta > 0) ? (100.0f * static_cast<float>(dropDelta) / static_cast<float>(recvDelta)) : 0.0f; // 计算丢帧率（百分比）

        LOG_DISPLAY_INFO("FPS=%.1f, dropped=%u, dropRate=%.1f%% (recv=%u)",
            currentFPS,
            static_cast<unsigned int>(dropDelta),
            dropRate,
            static_cast<unsigned int>(recvDelta));

        // 清空统计计数器，并且准备下一次统计
        s_frameCount = 0;
        s_lastStatsMs = now;  // 记录时间
        s_lastEnqueued = enqueuedNow; // 更新上次入队数为当前入队数
        s_lastDropped = droppedNow;   // 更新上次丢弃数为当前丢弃数
    }
}

// "画一帧 + 计时 + 统计延迟"三合一函数
void _measureAndDisplay(const FramePacket& pkt) 
{
    const uint32_t now = nowMs();  // 记录当前时间
    const uint32_t queueMs = (uint32_t)(now - pkt.enqueueMs); // 这帧在队列里等的时间

    // 计算渲染时间（t3-t4）
    const int64_t t3 = esp_timer_get_time();   // 开表记录时间
    const uint8_t updatedCells = processIncoming(pkt.data.data(), pkt.data.size());  // 画屏（updatedCells放的是际写到屏幕上的格子数（0~32）——差分渲染的返回值）
    const int64_t t4 = esp_timer_get_time();  // 停表记录时间，微秒

    _updateFpsStats(updatedCells);  // 更新帧率

    const uint32_t renderUs  = static_cast<uint32_t>(t4 - t3);  // 计算渲染延迟
    const uint32_t totalUs   = queueMs * 1000u + renderUs; // 端到端延迟（微秒）——排队 + 渲染的总时间

    // 300 帧后算平均值，所以先累加
    s_latQueueUs  += queueMs * 1000u;  // 排队延迟累加进总量
    s_latRenderUs += renderUs;  // 渲染延迟累加进总量
    if (totalUs > s_latMaxTotalUs) s_latMaxTotalUs = totalUs;  // 记录最大延迟
    ++s_latFrames;  // 延迟统计的帧数 +1——每次画完一帧就数一个

    if (s_latFrames % kLatencyLogInterval == 0) {  // 300帧输出一次
        const uint32_t avgQueueUs  = static_cast<uint32_t>(s_latQueueUs  / s_latFrames);  // 平均排队延迟
        const uint32_t avgRenderUs = static_cast<uint32_t>(s_latRenderUs / s_latFrames);  // 平均渲染延迟
        const uint32_t avgTotalUs  = avgQueueUs + avgRenderUs;  // 平均总延迟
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

// 帧入队函数（网络层收到帧后调它）
} // namespace

void frameBufferEnqueue(const uint8_t* data, size_t len, uint16_t frameIntervalMs) 
{
    std::lock_guard<std::mutex> lock(s_cacheMutex);  // 上锁
    const uint32_t now = nowMs();  // 记录当前时间（入队时间戳）
    uint32_t droppedByReplace = 0;

    // 立即帧（interval=0）只保留最近 N 帧：仅淘汰旧的立即帧，不丢普通帧，
    // 避免一张立即帧把整个队列（含普通帧）清空
    if (frameIntervalMs == 0) {
        // 统计队列中已有的立即帧数量
        size_t immediateCount = 0;
        for (const auto& pkt : s_frameCache) {
            if (pkt.frameIntervalMs == 0) {immediateCount++;}
        }
        // 超过保留数就丢最旧的立即帧（从队头扫描找第一个立即帧）
        while (immediateCount >= FrameBufferConfig::ImmediateKeep) {
            for (auto it = s_frameCache.begin(); it != s_frameCache.end(); ++it) {
                if (it->frameIntervalMs == 0) {
                    s_frameCache.erase(it);
                    droppedByReplace++;
                    immediateCount--;
                    break;
                }
            }
        }
    }
    // 非立即帧（interval>0）只保留最近 N 帧，既控制延迟也给显示侧留出小幅追帧空间
    // 队列 ≥ 16 帧 → 丢最旧的 1 帧
    if (s_frameCache.size() >= FrameBufferConfig::MaxCacheSize && !s_frameCache.empty()) {
        s_frameCache.pop_front();  // 从队头出队
        droppedByReplace++;  // 丢弃数 +1
    }

    s_frameCache.push_back(FramePacket{std::vector<uint8_t>(data, data + len), now, frameIntervalMs});  // 新帧 push_back 进队列

    // 按真实最大允许延迟修剪（入队那一刻才发现"堆积太久了"）（可能一次丢多帧）
    uint32_t droppedByPolicy = 0;  // 统计本轮丢弃的帧数
    // 超容量 或 过期？→ 丢掉它（pop_front）→ 再看下一个队头
    while (!s_frameCache.empty()) {
        const bool tooMany = s_frameCache.size() > FrameBufferConfig::MaxCacheSize;
        const bool tooOld = (uint32_t)(now - s_frameCache.front().enqueueMs) > FrameBufferConfig::MaxLatencyMs;
        if (!tooMany && !tooOld) {break;}  // 不超容量且不过期，就跳出循环
        s_frameCache.pop_front();  // 从队头出队
        droppedByPolicy++;  // 丢弃数 +1
    }

    s_framesEnqueued++;  // 入队数 +1
    s_framesDropped += droppedByReplace + droppedByPolicy;  // 统计本轮因为立即帧和过期过长、帧丢弃的帧数
}

// 帧的"播放控制器"——从队列里按节奏取帧、画上屏
void tryDisplayCachedFrames() 
{
    constexpr uint8_t kMaxBurstPerTick = 3;  // 每轮最多画 3 帧（上限常量）
    uint8_t displayedThisTick = 0;  // 统计已显示的帧数

    // 每帧独立"锁内取帧 → 锁外渲染"，避免 LCD 慢速 GPIO 持锁阻塞 frameBufferClear
    while (displayedThisTick < kMaxBurstPerTick) {
        FramePacket pkt;
        bool isFirstFrame = false;      // 首次触发播放
        bool isImmediateFrame = false;  // 立即帧

        {
            std::lock_guard<std::mutex> lock(s_cacheMutex);  // 上锁
            if (s_frameCache.empty()) {break;}  // 队列空直接跳出

            uint32_t now = nowMs();  // 记录当前时间（显示时间戳）

            // 丢弃过期帧（仅 MAX_LATENCY_MS 一道防线，不再按队列深度跳帧）
            while (!s_frameCache.empty() && (uint32_t)(now - s_frameCache.front().enqueueMs) > FrameBufferConfig::MaxLatencyMs) {
                s_frameCache.pop_front();  // 队头超 1 秒 → 丢掉（过时的画面画了没意义）
                s_framesDropped++;
            }
            if (s_frameCache.empty()) {break;}  // 丢弃之后队列空直接跳出

            const uint16_t interval = s_frameCache.front().frameIntervalMs;  // 当前帧的间隔时间（毫秒）

            // 立即显示第一帧（首次触发播放）
            if (!s_isDisplayingCache) {
                s_isDisplayingCache = true;  // 设置正在播放标志
                s_lastDisplayTime = now;     // 记录当前播放时间（上次显示时间戳）
                pkt = std::move(s_frameCache.front());
                s_frameCache.pop_front();  // 显示完从队头出队
                isFirstFrame = true;
            }
            // 立即帧（interval=0）在入队侧已做"只保留最新N帧"，这里每轮仅显示一帧避免占满CPU。
            else if (interval == 0) {
                s_lastDisplayTime = now;  // 更新画完的时间戳
                pkt = std::move(s_frameCache.front());
                s_frameCache.pop_front();  // 显示完从队头出队
                isImmediateFrame = true;
            }
            // 非立即帧（interval>0）：等待间隔时间到
            else {
                if ((uint32_t)(now - s_lastDisplayTime) < interval) {break;}  // 没到时间，跳出等待

                s_lastDisplayTime += interval; // 累加而非赋值 now，避免吞帧后的连续加速
                // 若落差超过 2 帧说明卡帧较久，直接对齐 now 防止追帧风暴
                if ((uint32_t)(now - s_lastDisplayTime) > (uint32_t)(interval * 2)) {s_lastDisplayTime = now;}

                pkt = std::move(s_frameCache.front());
                s_frameCache.pop_front();
            }
        }  // 解锁——渲染在锁外执行，避免慢速 GPIO 阻塞其他任务

        _measureAndDisplay(pkt);  // 画屏（锁外）
        displayedThisTick++;  // 已显示帧数 +1

        if (isFirstFrame) {
            LOG_DISPLAY_VERBOSE("display buffer (first)");
            return;
        }
        if (isImmediateFrame) {break;}  // 立即帧每轮只画一张
    }

    if (displayedThisTick > 1) {
        LOG_DISPLAY_VERBOSE("display buffer (burst=%u)", static_cast<unsigned int>(displayedThisTick));
    }
    else if (displayedThisTick == 1) {LOG_DISPLAY_VERBOSE("display buffer (interval)");}

    // 如果播放完了,清除播放状态
    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        if (s_frameCache.empty()) {s_isDisplayingCache = false;}
    }
}

// 清空队列（全部丢弃）（深睡前清理、断线重置）
void frameBufferClear() 
{
    std::lock_guard<std::mutex> lock(s_cacheMutex);  // 上锁
    s_frameCache.clear();
}

// 查询积压几帧（监控/调试用）
size_t frameBufferPending() 
{
    std::lock_guard<std::mutex> lock(s_cacheMutex);
    return s_frameCache.size();
}