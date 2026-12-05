#pragma once

/**
 * @file status_bar_renderer.h
 * @brief 主菜单状态栏渲染与状态跟踪（电池 / WiFi / 时间）
 */

void statusBarRendererInit();
void statusBarRendererTick();
void renderStatusBar();
bool statusBarRendererNeedsRedraw();
