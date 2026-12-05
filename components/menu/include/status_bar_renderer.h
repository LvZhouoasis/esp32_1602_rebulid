#pragma once

// 主菜单状态栏渲染与状态跟踪（电池 / WiFi / 时间）

void statusBarRendererInit();  // 初始化状态栏
void statusBarRendererTick();  // 周期性更新（读电量/WiFi/时间）
void renderStatusBar();  // 画状态栏到屏幕
bool statusBarRendererNeedsRedraw();    // 查屏幕是否需要重画
