#include "ui/animations.h"

#include <cstring>

#include "esp_timer.h"

namespace {

uint32_t nowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

// WiFi 搜索动画（4 帧）
const uint8_t wifi0[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
const uint8_t wifi1[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04};
const uint8_t wifi2[8] = {0x00, 0x00, 0x00, 0x04, 0x0A, 0x00, 0x00, 0x04};
const uint8_t wifi3[8] = {0x0E, 0x11, 0x00, 0x04, 0x0A, 0x00, 0x00, 0x04};
const uint8_t* wifiFrames[] = {wifi0, wifi1, wifi2, wifi3};

// 加载中 spinner（12 帧）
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
    .name = "wifi_searching",
    .frameCount = 4,
    .frameDelay = 500,
    .currentFrame = 0,
    .lastUpdate = 0,
    .frames = wifiFrames,
    .enabled = false,
    .needToUpdate = false,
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

IconAnimation* s_anims[] = {&wifiSearchingAnimation, &spinnerAnimation, &wrongAnimation};
constexpr int s_animCount = 3;

} // namespace

void animationsRegister(IconAnimation& animation) {
    animation.currentFrame = 0;
    animation.lastUpdate = nowMs();
    animation.enabled = false;
}

IconAnimation* animationsGet(const char* animationName) {
    if (animationName == nullptr) {
        return nullptr;
    }
    for (int i = 0; i < s_animCount; ++i) {
        if (s_anims[i]->name != nullptr && std::strcmp(s_anims[i]->name, animationName) == 0) {
            return s_anims[i];
        }
    }
    return nullptr;
}

void animationsSetEnabled(const char* name, bool enable) {
    IconAnimation* anim = animationsGet(name);
    if (anim != nullptr) {
        anim->enabled = enable;
    }
}

void animationsUpdate() {
    animationsUpdate(nowMs());
}

void animationsUpdate(uint32_t nowMsArg) {
    for (int i = 0; i < s_animCount; ++i) {
        IconAnimation* anim = s_anims[i];
        if (!anim->enabled) {
            continue;
        }
        if (nowMsArg - anim->lastUpdate >= static_cast<uint32_t>(anim->frameDelay)) {
            anim->currentFrame = (anim->currentFrame + 1) % anim->frameCount;
            anim->lastUpdate = nowMsArg;
            anim->needToUpdate = true;
        }
    }
}

bool animationsGetNeedToUpdate() {
    for (int i = 0; i < s_animCount; ++i) {
        if (s_anims[i]->needToUpdate) {
            s_anims[i]->needToUpdate = false;
            return true;
        }
    }
    return false;
}
