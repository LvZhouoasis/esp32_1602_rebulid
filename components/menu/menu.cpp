/**
 * @file menu.cpp
 * @brief 菜单机械层：界面状态机、应用接口生命周期、菜单树注册、菜单任务。
 *
 * 菜单状态（inMenuMode / wirelessScreenActive / isReadyToDisplay /
 * s_menuBackRequested / _menuTaskHandle）为本文件内部状态，对外只留
 * 契约头的访问器。菜单树数据由 apps 组件经 menuRegisterTree() 注册。
 */

#include "menu.h"
#include "menu_navigator.h"
#include "status_bar_renderer.h"

#include <cstdio>
#include <string>

#include "button.h"
#include "buzzer.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lcd_driver.h"
#include "logger.h"
#include "sleep_manager.h"
#include "tcp_stream.h"
#include "time_sync.h"
#include "ui/animations.h"
#include "wifi_link.h"

namespace {

// =====================
// 内部常量（本组件自持）
// =====================

constexpr int kVisibleLines = 2;             // 1602 两行
constexpr uint32_t kButtonDebounceMs = 150;  // 按键消抖
constexpr uint32_t kActionDelayMs = 200;     // 动作间隔
constexpr int kMenuHistoryMaxDepth = 4;
constexpr uint32_t kMenuTaskStack = 16384;
constexpr UBaseType_t kMenuTaskPriority = 1;
constexpr int kMenuTaskCore = 0;
constexpr uint16_t kWirelessScreenPort = 13000;       // 无线推流端口
constexpr bool kAppInterfaceDefaultNetworkRequired = false;  // 应用界面默认不要求联网

// =====================
// 组件内部状态
// =====================

bool s_inMenuMode = true;
bool s_wirelessScreenActive = false;
volatile bool s_menuBackRequested = false;  // menuHandleBackAction 置位，菜单任务消费
TaskHandle_t s_menuTaskHandle = nullptr;

// =====================
// 菜单树注册表（apps 组件注册，索引 = MenuState 值）
// =====================

const Menu* s_menus = nullptr;
int s_menuCount = 0;
MenuState s_rootState = MENU_MAIN;

// =====================
// 菜单上下文与界面栈
// =====================

struct MenuContext {
    const Menu* currentMenu;
    int menuCursor;
    int scrollOffset;
    bool isDisplayNeedsUpdate;
};

MenuContext s_menuContext = {};

// 当前子界面处理函数：nullptr 表示处于菜单模式
InterfaceHandler s_currentHandler = nullptr;

// 菜单历史栈：进入子菜单/子界面时压栈，返回时弹栈恢复光标位置
struct MenuHistoryEntry {
    const Menu* menu;
    int menuCursor;
    int scrollOffset;
};

MenuHistoryEntry s_menuHistory[kMenuHistoryMaxDepth];
int s_menuHistoryDepth = 0;

// =====================
// 应用联网声明
// =====================

bool s_appInterfaceNetworkRequired = kAppInterfaceDefaultNetworkRequired;
bool s_appInterfaceNetworkRequiredOverridden = false;

// =====================
// 内部界面/联网声明辅助（不对外导出）
// =====================

void setCurrentInterface(InterfaceHandler handler);
void clearCurrentInterface();
void resetAppInterfaceNetworkRequiredToDefault();
void handleMenuInterface();

// =====================
// 内部辅助函数
// =====================

uint32_t nowMs()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

const Menu* rootMenu()
{
    return (s_menus != nullptr) ? &s_menus[s_rootState] : nullptr;
}

const Menu* getMenuByState(MenuState state)
{
    if (s_menus != nullptr && state >= MENU_MAIN && state < s_menuCount) {
        return &s_menus[static_cast<int>(state)];
    }
    return nullptr;
}

MenuState getMenuStateFromPtr(const Menu* menu)
{
    if (menu == nullptr || s_menus == nullptr) {
        return MENU_NONE;
    }
    for (int i = 0; i < s_menuCount; ++i) {
        if (menu == &s_menus[i]) {
            return static_cast<MenuState>(i);
        }
    }
    return MENU_NONE;
}

MenuState getParentMenuState(MenuState childState)
{
    if (childState == MENU_WIFI_CONFIG) {return MENU_SETTINGS;}
    return s_rootState;
}

bool isMainMenu(const Menu* menu)
{
    return menu != nullptr && menu == rootMenu();
}

// 根据当前运行状态决定菜单项是否隐藏（大创版无特殊隐藏逻辑）
bool shouldHideMenuItem(const Menu* menu, int menuItemIndex)
{
    if (!menu || menuItemIndex < 0 || menuItemIndex >= menu->itemCount) {
        return false;
    }
    return false;
}

void markDisplayNeedsUpdate()
{
    s_menuContext.isDisplayNeedsUpdate = true;
}

void onMenuPostActivate()
{
    globalButtonDelay(kActionDelayMs);
}

// =====================
// 导航回调集合（导航算法与业务规则解耦点）
// =====================

const MenuNavigationCallbacks kMenuNavigationCallbacks = {
    isMainMenu,
    shouldHideMenuItem,
    getMenuByState,
    markDisplayNeedsUpdate,
    onMenuPostActivate,
};

// =====================
// 导航 / 渲染内部流程
// =====================

void syncMenuNavigationState()
{
    MenuNavigationContext context = {
        s_menuContext.currentMenu,
        s_menuContext.menuCursor,
        s_menuContext.scrollOffset
    };
    menuNavigatorSyncState(&context, &kMenuNavigationCallbacks, kVisibleLines);
    s_menuContext.currentMenu = context.currentMenu;
    s_menuContext.menuCursor = context.menuCursor;
    s_menuContext.scrollOffset = context.scrollOffset;
}

void moveMenuCursorUp()
{
    MenuNavigationContext context = {
        s_menuContext.currentMenu,
        s_menuContext.menuCursor,
        s_menuContext.scrollOffset
    };
    menuNavigatorMoveUp(&context, &kMenuNavigationCallbacks, kVisibleLines);
    s_menuContext.currentMenu = context.currentMenu;
    s_menuContext.menuCursor = context.menuCursor;
    s_menuContext.scrollOffset = context.scrollOffset;
}

void moveMenuCursorDown()
{
    MenuNavigationContext context = {
        s_menuContext.currentMenu,
        s_menuContext.menuCursor,
        s_menuContext.scrollOffset
    };
    menuNavigatorMoveDown(&context, &kMenuNavigationCallbacks, kVisibleLines);
    s_menuContext.currentMenu = context.currentMenu;
    s_menuContext.menuCursor = context.menuCursor;
    s_menuContext.scrollOffset = context.scrollOffset;
}

void activateCurrentMenuItem()
{
    const Menu* menuBeforeActivate = s_menuContext.currentMenu;
    const int cursorBeforeActivate = s_menuContext.menuCursor;
    const int scrollBeforeActivate = s_menuContext.scrollOffset;

    MenuNavigationContext context = {
        s_menuContext.currentMenu,
        s_menuContext.menuCursor,
        s_menuContext.scrollOffset
    };
    menuNavigatorActivateCurrentItem(&context, &kMenuNavigationCallbacks, kVisibleLines);
    s_menuContext.currentMenu = context.currentMenu;
    s_menuContext.menuCursor = context.menuCursor;
    s_menuContext.scrollOffset = context.scrollOffset;

    if (s_menuContext.currentMenu == menuBeforeActivate) {
        return;
    }

    // 菜单发生了切换：优先在历史栈中找回目标菜单（Return 项跳回父菜单）
    for (int i = s_menuHistoryDepth - 1; i >= 0; --i) {
        if (s_menuHistory[i].menu == s_menuContext.currentMenu) {
            s_menuContext.menuCursor = s_menuHistory[i].menuCursor;
            s_menuContext.scrollOffset = s_menuHistory[i].scrollOffset;
            s_menuContext.isDisplayNeedsUpdate = true;
            s_menuHistoryDepth = i;
            return;
        }
    }
    // 目标菜单不在栈中：正向进入子菜单，压栈保存进入前的光标位置
    if (s_menuHistoryDepth < kMenuHistoryMaxDepth) {
        s_menuHistory[s_menuHistoryDepth++] = {
            menuBeforeActivate,
            cursorBeforeActivate,
            scrollBeforeActivate
        };
    } else {
        // 栈满仍继续深入会导致弹栈恢复错位，至少留下痕迹便于排查
        LOG_MENU_WARN("menu history stack full (%d), cursor restore may be wrong",
                      kMenuHistoryMaxDepth);
    }
}

// 读取一次“有效按键”（带去抖），未检测到返回 -1
int readMenuButtonOnce()
{
    for (int i = 0; i < BTN_COUNT; ++i) {
        if (isButtonReadyToRespond(static_cast<ButtonId>(i), kButtonDebounceMs)) {
            return i;
        }
    }
    return -1;
}

// 渲染普通菜单项一行（带 > 光标）
void renderMenuItemLine(const Menu* menu, int menuItemIndex, int visibleIndex, int lcdLine)
{
    if (!menu || menuItemIndex < 0 || menuItemIndex >= menu->itemCount) {
        lcdText(" ", lcdLine);
        return;
    }

    std::string itemName = menu->items[menuItemIndex].name;

    // 主菜单第 0 项：根据 WiFi 状态动态显示名称
    if (isMainMenu(menu) && menuItemIndex == 0) {
        itemName = (wifiLinkGetState() == WifiState::Connected) ? "Wireless Screen" : "Config WiFi";
    }

    if (s_menuContext.menuCursor == visibleIndex) {
        lcdText(">" + itemName, lcdLine);
    } else {
        lcdText(" " + itemName, lcdLine);
    }
}

// 根据菜单类型渲染 1602 可见窗口内容
void displayMenu(const Menu* menu, int scrollOffset)
{
    lcdResetCursor();

    if (isMainMenu(menu)) {
        // 主菜单：状态栏作为第 -1 项（虚拟项），可滚动但不可选中
        for (int i = 0; i < kVisibleLines; ++i) {
            const int displayIndex = scrollOffset + i;
            if (displayIndex == -1) {
                renderStatusBar();
            } else {
                renderMenuItemLine(menu, displayIndex, displayIndex, i + 1);
            }
        }
    } else {
        for (int i = 0; i < kVisibleLines; ++i) {
            const int visibleIndex = scrollOffset + i;
            const int menuItemIndex =
                menuNavigatorGetActualMenuIndexFromVisible(menu, visibleIndex, &kMenuNavigationCallbacks);
            if (menuItemIndex < 0) {
                lcdText(" ", i + 1);
                continue;
            }
            renderMenuItemLine(menu, menuItemIndex, visibleIndex, i + 1);
        }
    }
}

// 检测状态栏相关状态变化，决定是否需要重绘
bool checkStateChanges()
{
    return statusBarRendererNeedsRedraw();
}

// 返回动作本体（由菜单任务消费 s_menuBackRequested 后调用）
void performBackAction()
{
    // 非菜单页面（含无线显示/应用页面）统一回主菜单
    if (!s_inMenuMode) {
        buzzerPlayBackSound();
        s_inMenuMode = true;
        s_wirelessScreenActive = false;
        clearCurrentInterface();
        s_menuContext.currentMenu = rootMenu();
        s_menuContext.menuCursor = 0;
        s_menuContext.scrollOffset = -1;
        s_menuContext.isDisplayNeedsUpdate = true;
        s_menuHistoryDepth = 0;
        globalButtonDelay(kActionDelayMs);
        LOG_MENU_INFO("Power short press: return to main menu");
        return;
    }

    // 菜单内返回上一级：优先从历史栈恢复光标位置
    buzzerPlayBackSound();
    if (s_menuHistoryDepth > 0) {
        const MenuHistoryEntry& e = s_menuHistory[--s_menuHistoryDepth];
        s_menuContext.currentMenu = e.menu;
        s_menuContext.menuCursor = e.menuCursor;
        s_menuContext.scrollOffset = e.scrollOffset;
    } else {
        const MenuState currentMenuState = getMenuStateFromPtr(s_menuContext.currentMenu);
        const MenuState targetMenuState = getParentMenuState(currentMenuState);
        s_menuContext.currentMenu = getMenuByState(targetMenuState);
        s_menuContext.menuCursor = 0;
        s_menuContext.scrollOffset = (targetMenuState == s_rootState) ? -1 : 0;
    }
    s_menuContext.isDisplayNeedsUpdate = true;
    clearCurrentInterface();
    globalButtonDelay(kActionDelayMs);
    LOG_MENU_INFO("Power short press: back to menu, history depth=%d", s_menuHistoryDepth);
}

// 菜单状态处理入口，同时维持状态栏动画刷新
void handleMenuState()
{
    handleMenuInterface();
    if (s_menuContext.scrollOffset == -1 && animationsGetNeedToUpdate()) {
        s_menuContext.isDisplayNeedsUpdate = true;
    }
}

void dispatchCurrentInterfaceState()
{
    if (s_currentHandler != nullptr) {
        s_currentHandler();
    } else {
        handleMenuState();
    }
}

void menuTask(void* parameter)
{
    (void)parameter;
    while (!sleepManagerExitRequested()) {
        // 侧键长按（休眠进度覆盖层）期间暂停菜单处理，避免与覆盖层争抢 LCD
        if (buttonIsPressed(BTN_SIDE)) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        statusBarRendererTick();

        // 消费侧键短按的"返回"请求（由组装根经 menuHandleBackAction 置位）
        if (s_menuBackRequested) {
            s_menuBackRequested = false;
            performBackAction();
        }

        if (s_inMenuMode) {
            dispatchCurrentInterfaceState();
        }

        const bool interfaceActive = s_inMenuMode && isInSubInterface();
        const bool menuIdleNoSync = s_inMenuMode
            && !interfaceActive
            && !tcpStreamIsClientConnected()
            && (timeSyncGetState() != TIME_SYNC_IN_PROGRESS);
        vTaskDelay(pdMS_TO_TICKS(interfaceActive ? 5 : (menuIdleNoSync ? 120 : 50)));
    }

    LOG_MENU_DEBUG("_menuTask exiting...");
    s_menuTaskHandle = nullptr;
    vTaskDelete(nullptr);
}

}  // namespace

// =====================
// 子界面/联网声明/每帧处理（内部实现，不对外导出）
// =====================

namespace {

void setCurrentInterface(InterfaceHandler handler)
{
    // 进入子界面时将当前菜单上下文压栈，使返回时能回到正确菜单（BUG-17）
    if (handler != nullptr && s_menuHistoryDepth < kMenuHistoryMaxDepth) {
        s_menuHistory[s_menuHistoryDepth++] = {
            s_menuContext.currentMenu,
            s_menuContext.menuCursor,
            s_menuContext.scrollOffset
        };
    }
    s_currentHandler = handler;
    s_menuContext.isDisplayNeedsUpdate = true;
}

void clearCurrentInterface()
{
    s_currentHandler = nullptr;
    // 统一回收应用界面联网声明，避免退出路径绕过应用内部清理导致状态残留
    resetAppInterfaceNetworkRequiredToDefault();
    s_menuContext.isDisplayNeedsUpdate = true;
}

void resetAppInterfaceNetworkRequiredToDefault()
{
    s_appInterfaceNetworkRequired = kAppInterfaceDefaultNetworkRequired;
    s_appInterfaceNetworkRequiredOverridden = false;
}

void handleMenuInterface()
{
    syncMenuNavigationState();

    // 显示菜单项
    if (s_menuContext.isDisplayNeedsUpdate || checkStateChanges()) {
        displayMenu(s_menuContext.currentMenu, s_menuContext.scrollOffset);
        s_menuContext.isDisplayNeedsUpdate = false;
    }

    // 只处理一个键：一次循环最多响应一次输入
    switch (readMenuButtonOnce()) {
        case BTN_LEFT:
            buzzerPlayNavigateSound();
            moveMenuCursorUp();
            break;
        case BTN_RIGHT:
            buzzerPlayNavigateSound();
            moveMenuCursorDown();
            break;
        case BTN_CENTER:
            buzzerPlaySelectSound();
            activateCurrentMenuItem();
            break;
        default:
            break;
    }
}

}  // namespace

// =====================
// 子界面 API
// =====================

bool isInSubInterface()
{
    return s_currentHandler != nullptr;
}

void enterAppInterface(InterfaceHandler handler, bool networkRequired)
{
    s_wirelessScreenActive = false;
    setAppInterfaceNetworkRequired(networkRequired);
    setCurrentInterface(handler);
}

void exitAppInterface(uint32_t delayMs)
{
    // 弹出进入本应用时压入的菜单上下文，与侧键返回路径保持一致（BUG-17）
    if (s_menuHistoryDepth > 0) {
        const MenuHistoryEntry& e = s_menuHistory[--s_menuHistoryDepth];
        s_menuContext.currentMenu = e.menu;
        s_menuContext.menuCursor = e.menuCursor;
        s_menuContext.scrollOffset = e.scrollOffset;
        s_menuContext.isDisplayNeedsUpdate = true;
    }
    clearCurrentInterface();
    globalButtonDelay(delayMs);
}

bool appHandleCenterExit(uint32_t debounceMs, uint32_t delayMs)
{
    if (!isButtonReadyToRespond(BTN_CENTER, debounceMs)) {
        return false;
    }
    exitAppInterface(delayMs);
    return true;
}

bool appHandleLeftRightStep(int& value, int minValue, int maxValue, int step, uint32_t debounceMs)
{
    if (maxValue < minValue) {
        return false;
    }
    if (step <= 0) {
        step = 1;
    }

    int next = value;
    if (isButtonReadyToRespond(BTN_LEFT, debounceMs) && value > minValue) {
        next = (value - step < minValue) ? minValue : (value - step);
    } else if (isButtonReadyToRespond(BTN_RIGHT, debounceMs) && value < maxValue) {
        next = (value + step > maxValue) ? maxValue : (value + step);
    }

    if (next == value) {
        return false;
    }

    value = next;
    buzzerPlayNavigateSound();
    return true;
}

bool appShouldRunPeriodic(uint32_t& lastRunMs, uint32_t intervalMs)
{
    const uint32_t now = nowMs();
    if (intervalMs == 0 || static_cast<uint32_t>(now - lastRunMs) >= intervalMs) {
        lastRunMs = now;
        return true;
    }
    return false;
}

// =====================
// 应用联网声明
// =====================

void setAppInterfaceNetworkRequired(bool required)
{
    s_appInterfaceNetworkRequired = required;
    s_appInterfaceNetworkRequiredOverridden = true;
}

bool isAppInterfaceNetworkRequired()
{
    return s_appInterfaceNetworkRequired;
}

bool hasAppInterfaceNetworkRequirementOverride()
{
    return s_appInterfaceNetworkRequiredOverridden;
}

// =====================
// 菜单树注册与任务启动
// =====================

void menuRegisterTree(const Menu* menus, int menuCount, MenuState rootState)
{
    s_menus = menus;
    s_menuCount = menuCount;
    s_rootState = rootState;

    s_menuContext.currentMenu = rootMenu();
    s_menuContext.menuCursor = 0;
    s_menuContext.scrollOffset = (rootState == MENU_MAIN) ? -1 : 0;
    s_menuContext.isDisplayNeedsUpdate = true;
}

void initMenu()
{
    if (s_menus == nullptr) {
        LOG_MENU_ERROR("initMenu: menuRegisterTree() must be called first");
        return;
    }

    statusBarRendererInit();
    xTaskCreatePinnedToCore(menuTask, "_menuTask", kMenuTaskStack, nullptr,
                            kMenuTaskPriority, &s_menuTaskHandle, kMenuTaskCore);
}

// =====================
// 返回键请求 / 无线显示界面 / 状态查询
// =====================

void menuHandleBackAction()
{
    // 只发请求（内部置位），由 _menuTask 消费执行
    s_menuBackRequested = true;
}

void enterWirelessScreenInterface()
{
    LOG_MENU_INFO("Entering Wireless Screen");
    s_inMenuMode = false;
    s_wirelessScreenActive = true;

    if (!wifiLinkIsConnected()) {
        lcdText("WiFi Not Connected", 1);
        lcdText("Use Serial: wifi set", 2);
        LOG_MENU_INFO("WiFi not connected, use serial to configure");
        return;
    }

    tcpStreamStart();
    LOG_MENU_INFO("Wireless screen ensured TCP server on port %d", kWirelessScreenPort);

    WifiCredentials creds;
    const std::string ssid = wifiLinkLoadCredentials(creds) ? creds.ssid : std::string();

    char ipBuf[16] = "?.?.?.?";
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ipInfo{};
    if (netif != nullptr && esp_netif_get_ip_info(netif, &ipInfo) == ESP_OK) {
        snprintf(ipBuf, sizeof(ipBuf), IPSTR, IP2STR(&ipInfo.ip));
    }

    lcdText("SSID:" + ssid, 1);
    lcdText("IP:" + std::string(ipBuf), 2);
}

bool menuIsInMenuMode()
{
    return s_inMenuMode;
}

bool menuIsWirelessScreenActive()
{
    return s_wirelessScreenActive;
}
