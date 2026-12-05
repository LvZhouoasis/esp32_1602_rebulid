#pragma once

/**
 * @file menu_navigator.h
 * @brief 菜单导航内核：光标/滚动/可见项映射与激活流程。
 *        通过上下文与回调解耦导航算法与业务规则。
 */

#include "menu.h"

/** 菜单导航运行时上下文 */
typedef struct MenuNavigationContext {
    const Menu* currentMenu;
    int menuCursor;   ///< 光标在可见项中的索引
    int scrollOffset; ///< 列表滚动偏移（主菜单可为 -1 显示状态栏）
} MenuNavigationContext;

/** 菜单导航回调集合（由上层注入业务规则） */
typedef struct MenuNavigationCallbacks {
    bool (*isMainMenu)(const Menu* menu);
    bool (*shouldHideItem)(const Menu* menu, int menuItemIndex);
    const Menu* (*getMenuByState)(MenuState state);
    void (*onDisplayNeedsUpdate)();
    void (*onPostActivate)();
} MenuNavigationCallbacks;

int menuNavigatorGetVisibleMenuItemCount(const Menu* menu, const MenuNavigationCallbacks* callbacks);
int menuNavigatorGetActualMenuIndexFromVisible(const Menu* menu, int visibleIndex, const MenuNavigationCallbacks* callbacks);
void menuNavigatorFollowCursorToKeepVisible(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);
void menuNavigatorSyncState(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);
void menuNavigatorSwitchToMenu(MenuNavigationContext* context, const Menu* menu, const MenuNavigationCallbacks* callbacks, int visibleLines);
void menuNavigatorMoveUp(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);
void menuNavigatorMoveDown(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);
void menuNavigatorActivateCurrentItem(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines);
