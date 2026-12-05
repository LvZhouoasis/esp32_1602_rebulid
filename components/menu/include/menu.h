#pragma once

// 菜单系统机械层：界面状态机、应用接口生命周期、菜单树注册

#include <cstdint>

/** 界面处理函数（每帧调用） */
typedef void (*InterfaceHandler)();

void setCurrentInterface(InterfaceHandler handler); // 设置当前界面处理函数
void clearCurrentInterface(); // 清除当前界面
bool isInSubInterface(); // 查询是否在子界面（应用）里

// 进入应用界面（networkRequired=true 表示该应用需要联网）
void enterAppInterface(InterfaceHandler handler, bool networkRequired);
// 退出应用界面（delayMs是退出延时，单位毫秒）
void exitAppInterface(uint32_t delayMs = 200);
// 中键退出处理（应用通用）（debounceMs去抖时间，单位毫秒；delayMs退出延时，单位毫秒）
bool appHandleCenterExit(uint32_t debounceMs = 150, uint32_t delayMs = 200);
// 左右键步进处理（应用通用）（debounceMs去抖时间，单位毫秒）
bool appHandleLeftRightStep(int& value, int minValue, int maxValue, int step = 1, uint32_t debounceMs = 150);
// 周期任务判断（应用通用）
bool appShouldRunPeriodic(uint32_t& lastRunMs, uint32_t intervalMs);

// 菜单状态枚举类型
typedef enum MenuState {
    MENU_NONE = -1,
    MENU_MAIN,
    MENU_SETTINGS,
    MENU_WIFI_CONFIG,
    MENU_ABOUT
} MenuState;

// 菜单项（名字/动作/跳转）
typedef struct MenuItem {
    const char* name;
    void (*action)();
    MenuState nextState;
} MenuItem;

// 菜单（一组菜单项）
typedef struct Menu {
    const MenuItem* items;
    int itemCount;
} Menu;

// 菜单的"当前状态"
typedef struct MenuContext {
    const Menu* currentMenu; // 当前显示哪个菜单（指针）
    int menuCursor;      // 光标在第几项
    int scrollOffset;    // 列表滚动位置（菜单项多于屏幕行数时用）
    bool isDisplayNeedsUpdate; // 脏标记（是否需要重画）
} MenuContext;

/** 应用联网声明（供 main 功耗策略查询） */
void setAppInterfaceNetworkRequired(bool required); // 声明当前应用需要联网
void resetAppInterfaceNetworkRequiredToDefault(); // 重置当前应用联网声明为默认值
bool isAppInterfaceNetworkRequired(); // 查询当前应用是否需要联网

/** 启动注册应用并附带联网声明的模板动作 */
template <void (*EnterFn)(), bool NetworkRequired>
// 启动应用+声明联网
inline void menuLaunchRegisteredApp()
{
    EnterFn();
    if (isInSubInterface()) {
        setAppInterfaceNetworkRequired(NetworkRequired);
    }
}

// 菜单项快捷宏
#define APP_MENU_ITEM(NAME, ENTER_FN, NETWORK_REQUIRED) \
    { NAME, menuLaunchRegisteredApp<ENTER_FN, NETWORK_REQUIRED>, MENU_NONE }

// 注册菜单树（由 apps 组件在 initMenu() 前调用一次）
// menus菜单数组，按 MenuState 枚举序一一对应（索引 = MenuState 值）
// menuCount 菜单数量
// 根菜单状态（MENU_MAIN）
void menuRegisterTree(const Menu* menus, int menuCount, MenuState rootState);

// 启动菜单任务（需先 menuRegisterTree）
void initMenu();

// 每帧菜单处理函数
void handleMenuInterface();

// 返回键处理
void menuHandleBackAction();

// 进入推流显示界面
void enterWirelessScreenInterface();

// 状态查询函数
bool menuIsInMenuMode();  // 查询是否在菜单模式
bool menuIsWirelessScreenActive(); // 查询是否在推流界面激活中
