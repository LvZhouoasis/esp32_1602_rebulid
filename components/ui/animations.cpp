#include "ui/animations.h"

#include <cstring>

#include "esp_timer.h"

namespace {

// 获取时间
uint32_t nowMs() {return static_cast<uint32_t>(esp_timer_get_time() / 1000);}

// WiFi 搜索动画（4 帧）
const uint8_t wifi0[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const uint8_t wifi1[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04};
const uint8_t wifi2[8] = {0x00, 0x00, 0x00, 0x04, 0x0A, 0x00, 0x00, 0x04};
const uint8_t wifi3[8] = {0x0E, 0x11, 0x00, 0x04, 0x0A, 0x00, 0x00, 0x04};
const uint8_t* wifiFrames[] = {wifi0, wifi1, wifi2, wifi3};

// 加载中 spinner（12 帧）（加载转圈动画）
const uint8_t spn0[8]  = {0x00, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const uint8_t spn1[8]  = {0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const uint8_t spn2[8]  = {0x00, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
const uint8_t spn3[8]  = {0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00};
const uint8_t spn4[8]  = {0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00};
const uint8_t spn5[8]  = {0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00};
const uint8_t spn6[8]  = {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00};
const uint8_t spn7[8]  = {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00};
const uint8_t spn8[8]  = {0x00, 0x00, 0x00, 0x00, 0x10, 0x08, 0x00, 0x00};
const uint8_t spn9[8]  = {0x00, 0x00, 0x00, 0x10, 0x10, 0x00, 0x00, 0x00};
const uint8_t spn10[8] = {0x00, 0x00, 0x10, 0x10, 0x00, 0x00, 0x00, 0x00};
const uint8_t spn11[8] = {0x00, 0x08, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00};
const uint8_t* spinnerFrames[] = {spn0, spn1, spn2, spn3, spn4, spn5,
                                  spn6, spn7, spn8, spn9, spn10, spn11};

// 错误闪烁（2 帧）
const uint8_t wrong0[8] = {0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x00, 0x00};
const uint8_t wrong1[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const uint8_t* wrongFrames[] = {wrong0, wrong1};

IconAnimation wifiSearchingAnimation = {
    .name = "wifi_searching",  // 名字
    .frameCount = 4,           // 动画帧数
    .frameDelay = 500,         // 每帧显示时长
    .currentFrame = 0,         // 当前帧序号
    .lastUpdate = 0,           // 上次更新的时间戳
    .frames = wifiFrames,      // 帧数据指针数组
    .enabled = false,          // 动画是否启用
    .needToUpdate = false,     // 是否需要更新显示
};

IconAnimation spinnerAnimation = {
    .name = "spinner",
    .frameCount = 12,
    .frameDelay = 100,
    .currentFrame = 0,
    .lastUpdate = 0,
    .frames = spinnerFrames,
    .enabled = false,
    .needToUpdate = false,
};

IconAnimation wrongAnimation = {
    .name = "wrong",
    .frameCount = 2,
    .frameDelay = 800,
    .currentFrame = 0,
    .lastUpdate = 0,
    .frames = wrongFrames,
    .enabled = false,
    .needToUpdate = false,
};

// 动画注册表——把三个动画对象的地址存进数组
IconAnimation* s_anims[] = {&wifiSearchingAnimation, &spinnerAnimation, &wrongAnimation};
constexpr int s_animCount = 3;  // 动画数量

} // namespace

namespace Animations {

// 复位动画的播放状态
void registerAnimation(IconAnimation& animation)
{
    animation.currentFrame = 0;      // 回到第 0 帧
    animation.lastUpdate = nowMs();  // 记录时间戳（换帧计时器从现在开始）
    animation.enabled = false;       // 默认不播放（要用时 setEnable(true) 开）
}

// 按名字查动画
IconAnimation* getAnimation(const char* animationName)
{
    if (animationName == nullptr) {return nullptr;}
    for (int i = 0; i < s_animCount; ++i) {
        if (s_anims[i]->name != nullptr && std::strcmp(s_anims[i]->name, animationName) == 0) {return s_anims[i];}  // 比对名字来找出
    }
    return nullptr;
}

// 设置动画是否启用
void setEnable(const char* name, bool enable)
{
    IconAnimation* anim = getAnimation(name);
    if (anim != nullptr) {anim->enabled = enable;}
}

// 更新所有动画
void update() {update(nowMs());}    // 无参更新函数（自己取当前时刻）

// 更新所有动画（有参更新函数）调用者已经取过时间了，传进来避免重复取
void update(uint32_t nowMsArg) {
    for (int i = 0; i < s_animCount; ++i) {
        IconAnimation* anim = s_anims[i];   // 遍历所有动画
        if (!anim->enabled) {continue;}  // 没有启用动画就下一个
        if (nowMsArg - anim->lastUpdate >= static_cast<uint32_t>(anim->frameDelay)) {  // 显示时间到就换下一帧
            anim->currentFrame = (anim->currentFrame + 1) % anim->frameCount; // 循环播放下一帧
            anim->lastUpdate = nowMsArg;  // 更新时间戳
            anim->needToUpdate = true;    // 换帧，标记当前帧需要重新画
        }
    }
}

// 查"屏幕需要重画吗"
bool getNeedToUpdate()
{
    for (int i = 0; i < s_animCount; ++i) {
        if (s_anims[i]->needToUpdate) {
            s_anims[i]->needToUpdate = false;
            return true;
        }
    }
    return false;
}

} // namespace Animations
