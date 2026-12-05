// 菜单导航内核：光标/滚动/可见项映射与激活流程。

#include "menu_navigator.h"

namespace {

// 数值钳位工具——把一个数限制在 [lo, hi] 范围内
// 导航算法里光标和偏移量经常需要"修正"——比如用户连按几次"上移"，光标可能算出 -1（越界）；菜单项只有 3 个时，光标可能算出 5（越界）
int clampIndex(int value, int lo, int hi){return value < lo ? lo : (value > hi ? hi : value);}

}  // namespace

// 遍历菜单项，计数可见项数量
int menuNavigatorGetVisibleMenuItemCount(const Menu* menu, const MenuNavigationCallbacks* callbacks)
{
    if (!menu || !callbacks || !callbacks->shouldHideItem) {return 0;}  // 三重空指针检查（防呆）

    int visibleCount = 0; // 可见项计数器
    // 遍历所有菜单项
    for (int i = 0; i < menu->itemCount; ++i) {
        // 问回调："第 i 项要隐藏吗？"不隐藏才计数
        if (!callbacks->shouldHideItem(menu, i)) {visibleCount++;}
    }
    return visibleCount;
}

// 根据可见项索引，找到实际菜单项索引
// 返回实际菜单项下标，不用数组，因为开数组浪费内存，菜单也就4-5项，查找也很快）
int menuNavigatorGetActualMenuIndexFromVisible(const Menu* menu, int visibleIndex, const MenuNavigationCallbacks* callbacks)
{
    if (!menu || !callbacks || !callbacks->shouldHideItem || visibleIndex < 0) {return -1;}

    int currentVisibleIndex = 0;
    // 遍历菜单项
    for (int i = 0; i < menu->itemCount; ++i) {
        if (callbacks->shouldHideItem(menu, i)) {continue;}  // 隐藏的就跳过，进行下一轮
        if (currentVisibleIndex == visibleIndex) {return i;} // 等于目标可见序号，返回实际下标 i
        currentVisibleIndex++; // 可见项索引增加
    }
    return -1;  // 全找完没找到 → 返回 -1
}

// 滚动跟随光标(保证光标始终在屏幕可见范围内)
// 三个参数：context（光标/偏移状态）、callbacks（业务规则回调）、visibleLines（屏幕能显示几行菜单）
void menuNavigatorFollowCursorToKeepVisible(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines)
{
    if (!context || !callbacks || !context->currentMenu || visibleLines <= 0) {return;}

    // 菜单的特殊约定（表示"显示状态栏，不滚动"）——这种情况下不需要调整滚动
    if (context->scrollOffset < 0) {return;}  // -1 表示主菜单显示状态栏

    const int visibleCount = menuNavigatorGetVisibleMenuItemCount(context->currentMenu, callbacks);  // 算可见项总数作为滚动范围
    if (visibleCount <= 0) {  // 空菜单保护
        context->menuCursor = 0;    // 空菜单时，光标设为 0
        context->scrollOffset = 0;  // 空菜单时，滚动偏移量设为 0
        return;
    }

    context->menuCursor = clampIndex(context->menuCursor, 0, visibleCount - 1); // 控制光标钳位
    if (context->menuCursor < context->scrollOffset) {context->scrollOffset = context->menuCursor;}  // 光标在窗口之上，移动窗口显示到光标的位置
    else if (context->menuCursor >= context->scrollOffset + visibleLines) {context->scrollOffset = context->menuCursor - visibleLines + 1;}  // 光标在窗口之下，移动窗口显示到光标的位置

    int maxScrollOffset = visibleCount - visibleLines;  // 窗口不能滑到"菜单外面"
    if (maxScrollOffset < 0) {maxScrollOffset = 0;}   // 边界时0
    context->scrollOffset = clampIndex(context->scrollOffset, 0, maxScrollOffset);  // 拉回合法范围
}

// 状态同步器（光标/滚动/可见项映射与激活流程）
void menuNavigatorSyncState(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines)
{
    if (!context || !callbacks || !context->currentMenu || !callbacks->isMainMenu) {return;}

    const bool isMain = callbacks->isMainMenu(context->currentMenu);  // 是否为主菜单
    const int visibleItemCount = menuNavigatorGetVisibleMenuItemCount(context->currentMenu, callbacks);   // 可见项总数

    if (visibleItemCount <= 0) {  // 空菜单保护
        context->menuCursor = 0;
        // 可见项 = 0 → 光标归 0，偏移归 -1（主菜单）或 0（子菜单）
        context->scrollOffset = isMain ? -1 : 0; 
        return;
    }

    context->menuCursor = clampIndex(context->menuCursor, 0, visibleItemCount - 1);

    // 在主菜单和不在主菜单的偏移处理
    if (isMain) {if (context->scrollOffset < -1) {context->scrollOffset = -1;}}
    else if (context->scrollOffset < 0) {context->scrollOffset = 0;}

    menuNavigatorFollowCursorToKeepVisible(context, callbacks, visibleLines);  // 保证光标可见
}

// 切换到新菜单——换菜单后重置光标/偏移，通知重画
void menuNavigatorSwitchToMenu(MenuNavigationContext* context, const Menu* menu, const MenuNavigationCallbacks* callbacks, int visibleLines)
{
    if (!context || !callbacks || !callbacks->isMainMenu || !menu) {return;}

    context->currentMenu = menu;   // 更新目标菜单
    context->menuCursor = 0;       // 光标归零——新菜单从第一项开始选中
    context->scrollOffset = callbacks->isMainMenu(menu) ? -1 : 0;  // 主菜单显示状态栏，子菜单不显示状态栏
    menuNavigatorSyncState(context, callbacks, visibleLines);  // 同步状态，确保光标可见
    // 通知"屏幕需要重画"——调回调告诉上层"菜单变了，该刷新显示了"
    if (callbacks->onDisplayNeedsUpdate) {callbacks->onDisplayNeedsUpdate();}
}

// 上移光标（光标在第一项时，滚动偏移量归 -1）
void menuNavigatorMoveUp(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines)
{
    if (!context || !callbacks || !callbacks->isMainMenu) {return;}

    menuNavigatorSyncState(context, callbacks, visibleLines);

    if (callbacks->isMainMenu(context->currentMenu)) {
        if (context->menuCursor > 0) {context->menuCursor--;}
        else if (context->scrollOffset > -1) {context->scrollOffset = -1;}
    }
    else if (context->menuCursor > 0) {context->menuCursor--;}

    menuNavigatorSyncState(context, callbacks, visibleLines);
    if (callbacks->onDisplayNeedsUpdate) {callbacks->onDisplayNeedsUpdate();}
}

// 下移光标（光标在最后一项时，滚动偏移量归 0）
void menuNavigatorMoveDown(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines)
{
    if (!context || !callbacks || !callbacks->isMainMenu) {return;}

    menuNavigatorSyncState(context, callbacks, visibleLines);

    const int visibleItemCount = menuNavigatorGetVisibleMenuItemCount(context->currentMenu, callbacks);
    if (visibleItemCount <= 0) {
        if (callbacks->onDisplayNeedsUpdate) {callbacks->onDisplayNeedsUpdate();}
        return;
    }

    if (callbacks->isMainMenu(context->currentMenu) && context->scrollOffset == -1 && context->menuCursor == 0) {context->scrollOffset = 0;}
    else {context->menuCursor = clampIndex(context->menuCursor + 1, 0, visibleItemCount - 1);}

    menuNavigatorSyncState(context, callbacks, visibleLines);
    if (callbacks->onDisplayNeedsUpdate) {callbacks->onDisplayNeedsUpdate();}
}

// "确认"操作——用户按中键确认时的处理
void menuNavigatorActivateCurrentItem(MenuNavigationContext* context, const MenuNavigationCallbacks* callbacks, int visibleLines)
{
    if (!context || !callbacks || !callbacks->getMenuByState) {return;}

    menuNavigatorSyncState(context, callbacks, visibleLines);

    const int actualMenuIndex =
        menuNavigatorGetActualMenuIndexFromVisible(context->currentMenu, context->menuCursor, callbacks);
    // 翻译失败（可见下标越界）→ 通知重画 + 返回（不执行任何操作）
    if (actualMenuIndex < 0) {
        if (callbacks->onDisplayNeedsUpdate) {callbacks->onDisplayNeedsUpdate();}
        return;
    }
    // 取到菜单项——拿到名字、动作函数、跳转状态三件套
    const MenuItem& item = context->currentMenu->items[actualMenuIndex];

    if (item.nextState != MENU_NONE) {
        const Menu* nextMenu = callbacks->getMenuByState(item.nextState);
        if (nextMenu) {
            menuNavigatorSwitchToMenu(context, nextMenu, callbacks, visibleLines);
            if (callbacks->onPostActivate) {callbacks->onPostActivate();}
            return;
        }
    }

    if (item.action) {
        item.action();
        if (callbacks->onPostActivate) {callbacks->onPostActivate();}
    }

    menuNavigatorSyncState(context, callbacks, visibleLines);
    if (callbacks->onDisplayNeedsUpdate) {callbacks->onDisplayNeedsUpdate();}
}
