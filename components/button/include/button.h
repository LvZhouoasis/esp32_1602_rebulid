#pragma once

#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/**
 * @file button.h
 * @brief 按键组件：GPIO 扫描 + 去抖 + 长按检测，经回调向业务层投递事件
 *
 * 与菜单/应用层完全解耦：组件不 include 任何 menu/app/network 头文件，
 * 业务语义（菜单返回、休眠进度 UI、TCP 上报等）由 ButtonCallbacks 的上层实现承担。
 * 引脚与时间参数经 ButtonConfig 传入，不依赖 mydefine.h。
 */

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
    uint32_t debounceMs = 20;        ///< 按下确认去抖
    uint32_t scanIntervalMs = 20;    ///< 扫描任务周期
    uint32_t longPressStartMs = 300;     ///< 长按起点
    uint32_t longPressCompleteMs = 1800; ///< 长按完成阈值
};

struct ButtonCallbacks {
    void (*onPress)(ButtonId id);          ///< 去抖确认按下
    void (*onRelease)(ButtonId id);        ///< 松开
    void (*onShortPress)(ButtonId id);     ///< 短按松开（侧键 <300ms 的“返回”动作）
    void (*onLongPress)(ButtonId id);      ///< 长按起点（侧键 300ms 处显示 overlay）
    void (*onLongPressProgress)(ButtonId id, uint8_t percent); ///< 长按进度 0-100
    void (*onLongPressComplete)(ButtonId id); ///< 长按到阈值（触发休眠）
    void (*onLongPressCancel)(ButtonId id);   ///< 长按中途松开（恢复 overlay）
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
