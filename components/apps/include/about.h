#pragma once

/**
 * @file about.h
 * @brief 关于应用：构建信息、关于我、关于项目，多页左右翻页。
 */

/** @brief 进入"关于我"界面（非阻塞，注册到状态机） */
void enterAboutMeInterface();

/** @brief 进入"关于项目"界面（非阻塞，注册到状态机） */
void enterAboutProjectInterface();

/** @brief 进入"构建信息"界面（非阻塞，注册到状态机） */
void enterBuildInfoInterface();
