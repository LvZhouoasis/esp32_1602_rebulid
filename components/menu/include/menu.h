#pragma once

/**
 * @file menu.h
 * @brief 菜单系统机械层：界面状态机、应用接口生命周期、菜单树注册。
 *
 * 组件职责边界：
 *  - 本组件只提供「机械」：类型、导航、界面栈、状态栏、菜单任务。
 *  - 具体菜单树（MenuItem 数组）由 apps 组件定义，并通过 menuRegisterTree() 注册。
 *  - 本组件不得 include 任何应用层头文件。
 */

#include <cstdint>

/** 界面处理函数（每帧调用） */
typedef void (*InterfaceHandler)();

bool isInSubInterface();

/** 进入应用界面（networkRequired=true 表示该应用需要联网） */
void enterAppInterface(InterfaceHandler handler, bool networkRequired);
void exitAppInterface(uint32_t delayMs = 200);
bool appHandleCenterExit(uint32_t debounceMs = 150, uint32_t delayMs = 200);
bool appHandleLeftRightStep(int& value, int minValue, int maxValue,
                            int step = 1, uint32_t debounceMs = 150);
bool appShouldRunPeriodic(uint32_t& lastRunMs, uint32_t intervalMs);

typedef enum MenuState {
    MENU_NONE = -1,
    MENU_MAIN,
    MENU_SETTINGS,
    MENU_WIFI_CONFIG,
    MENU_ABOUT
} MenuState;

typedef struct MenuItem {
    const char* name;
    void (*action)();
    MenuState nextState;
} MenuItem;

typedef struct Menu {
    const MenuItem* items;
    int itemCount;
} Menu;

/** 应用联网声明（供 main 功耗策略查询；原 network.h 的全局策略收编于此） */
void setAppInterfaceNetworkRequired(bool required);
bool isAppInterfaceNetworkRequired();
bool hasAppInterfaceNetworkRequirementOverride();

/** 启动注册应用并附带联网声明的模板动作 */
template <void (*EnterFn)(), bool NetworkRequired>
inline void menuLaunchRegisteredApp()
{
    EnterFn();
    if (isInSubInterface() && !hasAppInterfaceNetworkRequirementOverride()) {
        setAppInterfaceNetworkRequired(NetworkRequired);
    }
}

#define APP_MENU_ITEM(NAME, ENTER_FN, NETWORK_REQUIRED) \
    { NAME, menuLaunchRegisteredApp<ENTER_FN, NETWORK_REQUIRED>, MENU_NONE }

/**
 * @brief 注册菜单树（由 apps 组件在 initMenu() 前调用一次）
 * @param menus     菜单数组，按 MenuState 枚举序一一对应（索引 = MenuState 值）
 * @param menuCount 菜单数量
 * @param rootState 根菜单状态（MENU_MAIN）
 */
void menuRegisterTree(const Menu* menus, int menuCount, MenuState rootState);

/** 启动菜单任务（需先 menuRegisterTree） */
void initMenu();

/** 返回键请求（侧键短按，由组装根回调进来） */
void menuHandleBackAction();

/** 进入推流显示界面 */
void enterWirelessScreenInterface();

/** 状态查询 */
bool menuIsInMenuMode();
bool menuIsWirelessScreenActive();
