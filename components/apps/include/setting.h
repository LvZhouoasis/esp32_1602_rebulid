#pragma once

// 设置应用：亮度调节、音效开关、WiFi 重置、连接/电池信息、重启。

// 进入手动亮度调节界面
void enterBrightnessInterface();

// 切换按键音效状态（长按确认，走 config_store 持久化）
void _toggleSoundEffects();

// 清除 WiFi 配置并重启
void _resetWifi();

// 显示连接信息界面
void enterConnectInfoInterface();

// 进入电池信息界面（ADC 粗测）
void enterBatteryInfoInterface();

// 重启系统
void _rebootSystem();
