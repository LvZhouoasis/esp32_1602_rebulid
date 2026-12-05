#pragma once

/**
 * @file apps.h
 * @brief apps 组件注册入口：菜单树数据由本组件定义并注册到 menu 组件。
 */

/**
 * @brief 注册全部菜单树（main/initMenu() 前调用一次）
 */
void appsRegisterMenus();
