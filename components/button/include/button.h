#pragma once

#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum ButtonId {
    BTN_LEFT = 0,
    BTN_RIGHT,
    BTN_CENTER,
    BTN_SIDE,
    BTN_COUNT
};

struct ButtonConfig {
    int pinLeft = 9;                 ///< 左键 GPIO
    int pinCenter = 10;              ///< 中键 GPIO
    int pinRight = 11;               ///< 右键 GPIO
    int pinSide = 12;                ///< 侧键 GPIO（兼电源长按键）
    uint32_t debounceMs = 20;        ///< 按下确认去抖时间（ms）
    uint32_t scanIntervalMs = 20;    ///< 扫描任务周期
    uint32_t longPressStartMs = 300;     ///< 长按起点（ms）
    uint32_t longPressCompleteMs = 1800; ///< 长按完成阈值（ms）
};

struct ButtonCallbacks {
    void (*onPress)(ButtonId id);          ///< 去抖确认按下
    void (*onRelease)(ButtonId id);        ///< 松开
    void (*onShortPress)(ButtonId id);     ///< 短按松开
    void (*onLongPress)(ButtonId id);      ///< 长按起点
    void (*onLongPressProgress)(ButtonId id, uint8_t percent); ///< 长按进度 0-100
    void (*onLongPressComplete)(ButtonId id); ///< 长按到阈值
    void (*onLongPressCancel)(ButtonId id);   ///< 长按中途松开
};

void buttonSetCallbacks(const ButtonCallbacks& cb);
void initButtonsPin(const ButtonConfig& cfg = {});
void startButtonTask();
void buttonRequestStop();

bool buttonIsPressed(ButtonId id);
bool isButtonReadyToRespond(ButtonId id, uint32_t minIntervalMs = 150);
void globalButtonDelay(uint32_t delayMs = 200);

const char* buttonLabel(ButtonId id);
TaskHandle_t buttonScanTaskHandle();
TaskHandle_t buttonHandleTaskHandle();
