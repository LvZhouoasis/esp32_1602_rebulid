#pragma once

/**
 * @file animations.h
 * @brief LCD 自定义字符帧动画引擎
 *
 * 内置动画（按调用面保留）："wifi_searching" / "spinner" / "wrong"。
 * 帧时间戳为 uint32_t 毫秒，由调用方传入，或由 animationsUpdate() 内部
 * 用 esp_timer_get_time()/1000 生成。
 */

#include <cstdint>

/// 单个图标动画的播放状态与帧数据
struct IconAnimation {
    const char* name;             ///< 动画名（查找键）
    int frameCount;               ///< 帧数
    int frameDelay;               ///< 帧间隔（毫秒）
    int currentFrame;             ///< 当前帧序号
    uint32_t lastUpdate;          ///< 上次换帧时间戳（毫秒）
    const uint8_t** frames;       ///< 帧字模指针数组（每帧 8 字节）
    bool enabled;                 ///< 是否在播放
    bool needToUpdate;            ///< 有帧推进待渲染
};

/// 复位动画播放状态（帧归零、禁用、时间戳置为当前毫秒）
void animationsRegister(IconAnimation& animation);

/// 按名称查找内置动画；未知名或 nullptr 返回 nullptr
IconAnimation* animationsGet(const char* animationName);

/// 启用 / 禁用指定动画
void animationsSetEnabled(const char* name, bool enable);

/// 推进所有已启用动画（时间戳取 esp_timer_get_time()/1000）
void animationsUpdate();

/// 推进所有已启用动画（时间戳由调用方传入，毫秒）
void animationsUpdate(uint32_t nowMs);

/// 是否有动画换帧待渲染（读取即清标志）
bool animationsGetNeedToUpdate();
