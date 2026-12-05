#pragma once

#include <cstddef>
#include <cstdint>

/*
0xAA55 推流帧解析组件：纯解析 + 渲染回调
*/

// 一帧待渲染的 1602 屏幕状态（32 个 DDRAM 单元 + 8 槽 CGRAM 点阵）
struct DisplayFrame {
    uint8_t ddram[32];
    uint8_t cgram[8][8];
    bool cgramUsed[8];
};

// 渲染回调：接收解析结果，返回实际写入 LCD 的单元数
/* using = 给类型起外号，指定FrameSink指这种函数的指针 */
using FrameSink = uint8_t (*)(const DisplayFrame&);

// 注册渲染回调
void protocolSetFrameSink(FrameSink sink);

// 开关推流（进菜单时关掉，防止推流干扰菜单显示）
void protocolSetEnabled(bool enabled);

// 纯解析推流帧
bool protocolParse(const uint8_t* raw, size_t len, DisplayFrame& out);

// 入口：开关检查 → 解析 → 调回调
uint8_t processIncoming(const uint8_t* raw, size_t len);