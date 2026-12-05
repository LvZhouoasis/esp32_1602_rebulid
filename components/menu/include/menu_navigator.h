#pragma once

// 菜单导航内核：光标/滚动/可见项映射与激活流程。
// 通过上下文与回调解耦导航算法与业务规则。

#include "menu.h"

//菜单导航运行时上下文
typedef struct MenuNavigationContext {
    const Menu* currentMenu;  // 当前菜单指针
    int menuCursor;   // 光标在可见项中的索引
    int scrollOffset; // 列表滚动偏移（主菜单可为 -1 显示状态栏）
} MenuNavigationContext;

// 导航回调集合（由上层注入业务规则）
typedef struct MenuNavigationCallbacks {
    bool (*isMainMenu)(const Menu* menu); // 查询是否为主菜单
    bool (*shouldHideItem)(const Menu* menu, int menuItemIndex); // 查询是否隐藏菜单项
    const Menu* (*getMenuByState)(MenuState state); // 获取指定状态的菜单
    void (*onDisplayNeedsUpdate)(); // 显示需要更新回调
    void (*onPostActivate)(); // 激活后回调
} MenuNavigationCallbacks;

// 可见菜单项数（扣掉隐藏的）
int menuNavigatorGetVisibleMenuItemCount(const Menu* menu, const MenuNavigationCallbacks* callbacks);
// 可见下标→实际下标
int menuNavigatorGetActualMenuIndexFromVisible(const Menu* menu, int visibleIndex, const MenuNavigationCallbacks* callbacks);
// 滚动跟随光标
void menuNavigatorFollowCursorToKeepVisible(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);
// 同步上下文状态
void menuNavigatorSyncState(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);
// 切换到指定菜单
void menuNavigatorSwitchToMenu(MenuNavigationContext* context, const Menu* menu, const MenuNavigationCallbacks* callbacks, int visibleLines);
// 上移光标
void menuNavigatorMoveUp(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);
// 下移光标
void menuNavigatorMoveDown(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);
// 激活当前菜单项
void menuNavigatorActivateCurrentItem(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);