#pragma once

// 关于应用：构建信息、关于我、关于项目，多页左右翻页。

// 进入"关于我"界面（非阻塞，注册到状态机）
void enterAboutMeInterface();

// 处理"关于我"界面逻辑，每帧调用
void handleAboutMeInterface();

// 处理"关于项目"界面逻辑，每帧调用
void handleAboutProjectInterface();

// 进入"关于项目"界面（非阻塞，注册到状态机） 
void enterAboutProjectInterface();

// 进入"构建信息"界面（非阻塞，注册到状态机）
void enterBuildInfoInterface();

// 处理"构建信息"界面逻辑，每帧调用
void handleBuildInfoInterface();