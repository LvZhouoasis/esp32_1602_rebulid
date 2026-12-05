#pragma once

// 时钟应用：NTP 时间同步状态守护 + LCD 时钟显示。

// 进入时钟界面
void enterClockInterface();

// 处理时钟界面状态机，每帧调用
void handleClockInterface();

// 更新 LCD 上的时钟显示 
void updateClockScreen();
