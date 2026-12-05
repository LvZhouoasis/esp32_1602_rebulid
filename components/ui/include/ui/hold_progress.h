#pragma once

/**
 * @file hold_progress.h
 * @brief 长按进度条渲染（1602 两行 LCD）
 */

#include <cstdint>

/**
 * @brief 渲染长按进度条（2 行 LCD）
 * @param title 第一行提示文案，会自动裁剪/补空格到 16 列
 * @param percent 进度百分比（0~100，超出按 100 处理）
 */
void renderHoldProgressBar(const char* title, uint8_t percent);
