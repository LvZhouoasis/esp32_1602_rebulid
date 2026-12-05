#pragma once

// LCD 自定义字符帧动画引擎

#include <cstdint>

// 单个图标动画的播放状态与帧数据
struct IconAnimation {
    const char* name;         // 动画名（查找键）
    int frameCount;           // 帧数(	动画有几帧)
    int frameDelay;           // 帧间隔，每帧显示多久（毫秒）
    int currentFrame;         // 当前显示第几帧
    uint32_t lastUpdate;      // 上次换帧时间戳（毫秒）
    const uint8_t** frames;   // 帧字模指针数组（每帧 8 字节）
    bool enabled;             // 是否在播放
    bool needToUpdate;        // 有帧推进待渲染，脏标记（"换了帧，需要重画"）
};

namespace Animations {

// 注册动画
// 复位动画播放状态（帧归零、禁用、时间戳置为当前毫秒）
void registerAnimation(IconAnimation& animation);

// 按名称查找内置动画；返回那个动画的指针
IconAnimation* getAnimation(const char* animationName);

// 启用 / 禁用指定动画
void setEnable(const char* name, bool enable);

// 推进所有已启用动画（时间戳取 esp_timer_get_time()/1000）
void update();

// 推进所有已启用动画（时间戳由调用方传入，毫秒）
void update(uint32_t nowMs);

// 是否有动画换帧待渲染（读取即清标志）
bool getNeedToUpdate();

} // namespace Animations
