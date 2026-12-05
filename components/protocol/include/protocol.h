#pragma once

#include <cstddef>
#include <cstdint>

/**
 * @file protocol.h
 * @brief 0xAA55 推流帧解析组件：纯解析 + 渲染回调，与 LCD/菜单解耦。
 */

/** @brief 一帧待渲染的 1602 屏幕状态（32 个 DDRAM 单元 + 8 槽 CGRAM 点阵） */
struct DisplayFrame {
    uint8_t ddram[32];
    uint8_t cgram[8][8];
    bool cgramUsed[8];
};

/**
 * @brief 渲染回调：接收解析结果，返回实际写入 LCD 的单元数
 */
using FrameSink = uint8_t (*)(const DisplayFrame&);

/**
 * @brief 注册渲染回调（如 lcdRenderDiff 适配器），传 nullptr 注销
 */
void protocolSetFrameSink(FrameSink sink);

/**
 * @brief 使能/禁用推流显示（菜单模式调用 false）
 * @note  仅 processIncoming 受此开关控制；protocolParse 不受影响
 */
void protocolSetEnabled(bool enabled);

/**
 * @brief 解析并调用 sink，返回实际更新单元数（禁用/失败返回 0）
 */
uint8_t processIncoming(const uint8_t* raw, size_t len);
