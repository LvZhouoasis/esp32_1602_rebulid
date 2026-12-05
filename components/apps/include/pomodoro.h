#pragma once

// 蕃茄钟应用：工作/休息两相计时，暂停、长按跳过。

// 进入蕃茄钟界面（非阻塞，注册到状态机）
void enterPomodoroInterface();

// 处理蕃茄钟界面状态机，每帧调用
void handlePomodoroInterface();
