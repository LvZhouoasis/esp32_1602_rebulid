// 菜单系统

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

// 常量定义
constexpr int kVisibleLines = 2;             // 屏幕可显示几行菜单
constexpr uint32_t kButtonDebounceMs = 150;  // 按键去抖间隔
constexpr uint32_t kActionDelayMs = 200;     // 操作后的通用延时（切换菜单/进应用后的缓冲）
constexpr int kMenuHistoryMaxDepth = 4;      // 菜单栈最大深度（最多嵌套 4 层菜单）
constexpr uint32_t kMenuTaskStack = 16384;   // 菜单任务的栈大小
constexpr UBaseType_t kMenuTaskPriority = 1; // 菜单任务优先级
constexpr int kMenuTaskCore = 0;             // 菜单任务绑哪个核
constexpr uint16_t kWirelessScreenPort = 13000;   // 推流界面的 TCP 端口号
constexpr bool kAppInterfaceDefaultNetworkRequired = false;  // 应用默认不需要联网（除非应用自己声明需要）

// 全局标识状态变量
bool s_inMenuMode = true;                   // 是否处于菜单模式
bool s_wirelessScreenActive = false;        // 是否激活推流界面
volatile bool s_menuBackRequested = false;  // menuHandleBackAction 置位，菜单任务消费
TaskHandle_t s_menuTaskHandle = nullptr;     // 菜单任务句柄

// 菜单树注册表（apps 组件注册，索引 = MenuState 值）
const Menu* s_menus = nullptr;        // 菜单数组指针
int s_menuCount = 0;                  // 菜单数量
MenuState s_rootState = MENU_MAIN;    // 根菜单状态（从哪个菜单开始）


// 菜单上下文与界面栈（当前菜单、光标位置、滚动位置、重画标志）
MenuContext s_menuContext = {};

// 当前子界面处理函数：nullptr 表示处于菜单模式
// 用户进"时钟"应用 → s_currentHandler = 时钟的处理函数
// 用户按返回       → s_currentHandler = 菜单的处理函数
InterfaceHandler s_currentHandler = nullptr;

// 菜单历史栈：进入子菜单/子界面时压栈，返回时弹栈恢复光标位置
struct MenuHistoryEntry {
    const Menu* menu;   // 来时的菜单（指针）
    int menuCursor;     // 来时光标在第几项
    int scrollOffset;   // 来时屏幕滚动位置
};

MenuHistoryEntry s_menuHistory[kMenuHistoryMaxDepth];  // 菜单历史栈数组
int s_menuHistoryDepth = 0;                          // 菜单历史栈当前深度

// 应用联网声明
bool s_appInterfaceNetworkRequired = kAppInterfaceDefaultNetworkRequired;  // 应用是否需要联网（默认不需要）
// 应用声明的可以覆盖默认


// 内部辅助函数
// 获取当前时间（毫秒级）
uint32_t nowMs(){return static_cast<uint32_t>(esp_timer_get_time() / 1000);}

// 返回"菜单系统的入口"（主菜单）——开机显示
const Menu* rootMenu(){return (s_menus != nullptr) ? &s_menus[s_rootState] : nullptr;}

// 按状态查菜单
const Menu* getMenuByState(MenuState state)
{
    // 菜单有效 且 状态在菜单数量范围内
    if (s_menus != nullptr && state >= MENU_MAIN && state < s_menuCount) {return &s_menus[static_cast<int>(state)];}  // 返回对应菜单
    return nullptr;
}

// 菜单指针找回状态枚举
MenuState getMenuStateFromPtr(const Menu* menu)
{
    if (menu == nullptr || s_menus == nullptr) {return MENU_NONE;}
    for (int i = 0; i < s_menuCount; ++i) {
        // 找到相同的菜单用下标返回状态枚举
        if (menu == &s_menus[i]) {return static_cast<MenuState>(i);}
    }
    return MENU_NONE;
}

// "返回上级菜单"的查找表
MenuState getParentMenuState(MenuState childState)
{
    if (childState == MENU_WIFI_CONFIG) {return MENU_SETTINGS;}
    return s_rootState;  // 其他直接返回主菜单
}

// 判断是否为主菜单（和根菜单是同一个对象（地址相同 = 同一个菜单）
bool isMainMenu(const Menu* menu){return menu != nullptr && menu == rootMenu();}

// 根据当前运行状态决定菜单项是否隐藏（是隐藏菜单的第几项）
bool shouldHideMenuItem(const Menu* menu, int menuItemIndex)
{
    if (!menu || menuItemIndex < 0 || menuItemIndex >= menu->itemCount) {return false;}
    return false;
}

// 标记显示需要更新（菜单内容变了（光标移了/切菜单了））
void markDisplayNeedsUpdate(){s_menuContext.isDisplayNeedsUpdate = true;}

// 菜单项执行完之后（进了应用/切了菜单），全局按键静默 200ms
void onMenuPostActivate(){globalButtonDelay(kActionDelayMs);}


// 导航回调集合 5 个函数指针组装成一个结构体（
const MenuNavigationCallbacks kMenuNavigationCallbacks = {
    isMainMenu,   // 判断是否为主菜单
    shouldHideMenuItem,  // 这项是否需要隐藏
    getMenuByState,       // 按状态查菜单
    markDisplayNeedsUpdate,  // 标记显示需要更新
    onMenuPostActivate,  // 菜单项执行完之后全局按键静默 200ms
};


// 导航 / 渲染内部流程
// 把全局变量打包成导航上下文、调算法、结果拷回来
void syncMenuNavigationState()
{
    // 建局部上下文——把全局s_menuContext里的三个字段（当前菜单指针、光标、偏移）拷贝到一个临时结构体里
    MenuNavigationContext context = {
        s_menuContext.currentMenu,
        s_menuContext.menuCursor,
        s_menuContext.scrollOffset
    };
    // 调导航算法的校正器
    // &context（要校正的状态）、&kMenuNavigationCallbacks（业务规则）、kVisibleLines（屏幕 2 行）
    menuNavigatorSyncState(&context, &kMenuNavigationCallbacks, kVisibleLines);
    // 结果拷回全局
    s_menuContext.currentMenu = context.currentMenu;
    s_menuContext.menuCursor = context.menuCursor;
    s_menuContext.scrollOffset = context.scrollOffset;
}

// 调导航算法的"上移"，并且把状态拷回全局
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

// 调导航算法的"下移"，并且把状态拷回全局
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

// "确认"的桥接器 + 菜单历史栈管理
void activateCurrentMenuItem()
{
    // 备份当前状态
    const Menu* menuBeforeActivate = s_menuContext.currentMenu;
    const int cursorBeforeActivate = s_menuContext.menuCursor;
    const int scrollBeforeActivate = s_menuContext.scrollOffset;
    // 临时变量，用于存储调用导航算法后的结果
    MenuNavigationContext context = {
        s_menuContext.currentMenu,
        s_menuContext.menuCursor,
        s_menuContext.scrollOffset
    };
    // 打包→调算法→拷回
    menuNavigatorActivateCurrentItem(&context, &kMenuNavigationCallbacks, kVisibleLines);
    s_menuContext.currentMenu = context.currentMenu;
    s_menuContext.menuCursor = context.menuCursor;
    s_menuContext.scrollOffset = context.scrollOffset;
    // 菜单没变说明只是执行了动作（没跳菜单）不用动历史栈，直接返回
    if (s_menuContext.currentMenu == menuBeforeActivate) {return;}

    // 菜单发生了切换：优先在历史栈中找回目标菜单（Return 项跳回父菜单）
    for (int i = s_menuHistoryDepth - 1; i >= 0; --i) {
        // 栈里的菜单 == 目标菜单
        if (s_menuHistory[i].menu == s_menuContext.currentMenu) {
            // 恢复光标/偏移（回到"来时的位置"）
            s_menuContext.menuCursor = s_menuHistory[i].menuCursor; 
            s_menuContext.scrollOffset = s_menuHistory[i].scrollOffset;
            s_menuContext.isDisplayNeedsUpdate = true;  // 标记显示需要更新
            s_menuHistoryDepth = i; // 更新历史栈深度（弹掉中间的层）
            return;
        }
    }
    // 目标菜单不在栈中：正向进入子菜单，压栈保存进入前的光标位置
    if (s_menuHistoryDepth < kMenuHistoryMaxDepth) {
        // 把当前菜单、光标、偏移压栈保存
        s_menuHistory[s_menuHistoryDepth++] = {
            menuBeforeActivate,
            cursorBeforeActivate,
            scrollBeforeActivate
        };
    }
    // 栈满仍继续深入会导致弹栈恢复错位，至少留下痕迹便于排查
    else {LOG_MENU_WARN("menu history stack full (%d), cursor restore may be wrong",kMenuHistoryMaxDepth);}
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
    // 参数非法
    if (!menu || menuItemIndex < 0 || menuItemIndex >= menu->itemCount) {
        lcdText(" ", lcdLine);
        return;
    }

    std::string itemName = menu->items[menuItemIndex].name;  // 取菜单项的名字

    // 主菜单第 0 项始终显示 "Wireless Screen"（进入后由 enterWirelessScreenInterface 处理 WiFi 未连接情况）
    if (isMainMenu(menu) && menuItemIndex == 0) {
        itemName = "Wireless Screen";
    }
    // 光标标记：光标在这行显示 >，不在就显示空格
    if (s_menuContext.menuCursor == visibleIndex) {lcdText(">" + itemName, lcdLine);}
    else {lcdText(" " + itemName, lcdLine);}
}

// 根据菜单类型渲染 1602 可见窗口内容
void displayMenu(const Menu* menu, int scrollOffset)
{
    lcdResetCursor();  // 重置光标到第一行第一个位置
    // 主菜单
    if (isMainMenu(menu)) {
        // 主菜单：状态栏作为第 -1 项（虚拟项），可滚动但不可选中
        for (int i = 0; i < kVisibleLines; ++i) {
            const int displayIndex = scrollOffset + i;
            if (displayIndex == -1) {renderStatusBar();}  // displayIndex == -1，画状态栏
            // 其他行：画普通菜单项
            else {renderMenuItemLine(menu, displayIndex, displayIndex, i + 1);}
        }
    }
    // 子菜单
    else {
        for (int i = 0; i < kVisibleLines; ++i) {
            const int visibleIndex = scrollOffset + i;  // 子菜单可见索引
            const int menuItemIndex = menuNavigatorGetActualMenuIndexFromVisible(menu, visibleIndex, &kMenuNavigationCallbacks);  // 子菜单实际索引
            if (menuItemIndex < 0) {  // 子菜单实际索引超出范围
                lcdText(" ", i + 1);
                continue;
            }
            renderMenuItemLine(menu, menuItemIndex, visibleIndex, i + 1); // 画普通菜单项
        }
    }
}

// 检测状态栏相关状态变化，决定是否需要重绘
bool checkStateChanges(){return statusBarRendererNeedsRedraw();}

// 返回动作本体（由菜单任务消费 s_menuBackRequested 后调用）
void performBackAction()
{
    // 非菜单页面（含无线显示/应用页面）统一回主菜单
    if (!s_inMenuMode) {
        buzzerPlayBackSound();   // 播放返回音效
        s_inMenuMode = true;     // 设置进入主菜单状态
        s_wirelessScreenActive = false;  // 关推流标志
        clearCurrentInterface();  // 清除当前界面处理函数
        s_menuContext.currentMenu = rootMenu();   // 回到主菜单
        s_menuContext.menuCursor = 0;             // 光标第0项
        s_menuContext.scrollOffset = -1;          // 滚动偏移-1（显示状态栏）
        s_menuContext.isDisplayNeedsUpdate = true;// 标记标记重画
        s_menuHistoryDepth = 0;                   // 清空历史栈
        globalButtonDelay(kActionDelayMs);        // 按键静默 200ms——防止按键余波立刻触发新操作
        LOG_MENU_INFO("Power short press: return to main menu");
        return;
    }

    // 菜单内返回上一级：优先从历史栈恢复光标位置
    buzzerPlayBackSound();   // 播放返回音效
    // 历史栈里有东西，说明之前从某个菜单进来的，那么走"弹栈恢复"路径
    if (s_menuHistoryDepth > 0) {
        const MenuHistoryEntry& e = s_menuHistory[--s_menuHistoryDepth];  // 弹栈恢复
        s_menuContext.currentMenu = e.menu;  // 恢复菜单指针
        s_menuContext.menuCursor = e.menuCursor;  // 恢复光标位置
        s_menuContext.scrollOffset = e.scrollOffset;  // 恢复滚动偏移
    }
    // 没有进入记录，走"查家谱"路径（getParentMenuState）
    else {
        // 当前菜单指针 → 状态枚举
        const MenuState currentMenuState = getMenuStateFromPtr(s_menuContext.currentMenu);
        // 查父菜单状态
        const MenuState targetMenuState = getParentMenuState(currentMenuState);
        s_menuContext.currentMenu = getMenuByState(targetMenuState);  // 切换到父级菜单
        s_menuContext.menuCursor = 0;  // 光标归零
        s_menuContext.scrollOffset = (targetMenuState == s_rootState) ? -1 : 0;  // 偏移按主/子菜单设 -1 或 0
    }
    s_menuContext.isDisplayNeedsUpdate = true;   // 标记标记重画
    clearCurrentInterface();                     // 清界面
    globalButtonDelay(kActionDelayMs);           // 按键静默 200ms——防止按键余波立刻触发新操作
    LOG_MENU_INFO("Power short press: back to menu, history depth=%d", s_menuHistoryDepth);
}

// 菜单状态处理入口，同时维持状态栏动画刷新
// 菜单界面的"每帧处理"
void handleMenuState()
{
    handleMenuInterface();  // 调菜单的主处理函数——读按键、处理导航/激活、画菜单
    if (s_menuContext.scrollOffset == -1 && Animations::getNeedToUpdate()) {s_menuContext.isDisplayNeedsUpdate = true;} // 主菜单 + 动画换帧了就标记重画
}

// 界面分发器（决定"这帧执行哪个界面的逻辑"）
void dispatchCurrentInterfaceState()
{
    if (s_currentHandler != nullptr) {s_currentHandler();} // 有自定义界面处理函数直接调用
    else {handleMenuState();}    // 没有自定义界面处理函数，调用菜单界面处理函数
}

// 菜单的"主任务
void menuTask(void* parameter)
{
    (void)parameter;
    // 深睡前收到退出标志就结束
    while (!sleepManagerExitRequested()) {
        // 侧键长按（休眠进度覆盖层）期间暂停菜单处理，避免与覆盖层争抢 LCD
        if (buttonIsPressed(BTN_SIDE)) {
            vTaskDelay(pdMS_TO_TICKS(20)); // 等 20ms 再查
            continue;
        }

        statusBarRendererTick(); // 状态栏：同步动画开关、限频读电池、推动画帧

        // 消费侧键短按的"返回"请求（由组装根经 menuHandleBackAction 置位）
        if (s_menuBackRequested) {
            s_menuBackRequested = false;  // 返回请求消除
            performBackAction();  // 执行返回动作本体
        }

        if (s_inMenuMode) {dispatchCurrentInterfaceState();} // 在菜单模式才执行界面逻辑（推流界面时菜单不工作，让推流接管屏幕）

        // 主菜单下，动态调整循环间隔（省 CPU）
        const bool interfaceActive = s_inMenuMode && isInSubInterface();  // 在应用界面（时钟/番茄钟）
        // 菜单空闲 + 无客户端 + 无 NTP 同步
        const bool menuIdleNoSync = s_inMenuMode
            && !interfaceActive
            && !tcpStreamIsClientConnected()
            && (timeSyncGetState() != TIME_SYNC_IN_PROGRESS);
        // 应用需要快速刷新（时50ms），菜单空闲 + 无客户端 + 无 NTP 同步（120ms）其他情况（50ms）
        vTaskDelay(pdMS_TO_TICKS(interfaceActive ? 5 : (menuIdleNoSync ? 120 : 50)));
    }
    // 收到深睡执行以下：
    LOG_MENU_DEBUG("_menuTask exiting...");
    s_menuTaskHandle = nullptr;
    vTaskDelete(nullptr);
}

}  // namespace


// 子界面 API
void setCurrentInterface(InterfaceHandler handler)
{
    // 进入子界面时将当前菜单上下文压栈，使返回时能回到正确菜单
    // 传入的函数有效 且 历史栈没满
    if (handler != nullptr && s_menuHistoryDepth < kMenuHistoryMaxDepth) {
        // 压栈
        s_menuHistory[s_menuHistoryDepth++] = {
            s_menuContext.currentMenu,
            s_menuContext.menuCursor,
            s_menuContext.scrollOffset
        };
    }
    s_currentHandler = handler;   // 设置当前界面处理函数
    s_menuContext.isDisplayNeedsUpdate = true;   // 标记标记重画
}

// 清除当前界面，退出应用回菜单
void clearCurrentInterface()
{
    s_currentHandler = nullptr;  // 清空界面指针
    // 统一回收应用界面联网声明，避免退出路径绕过应用内部清理导致状态残留
    resetAppInterfaceNetworkRequiredToDefault();  // 重置联网声明为默认
    s_menuContext.isDisplayNeedsUpdate = true;   // 标记重画
}

// 判断当前是否在应用界面（用s_currentHandler 有没有值判断）
bool isInSubInterface(){return s_currentHandler != nullptr;}

// 进入应用界面
void enterAppInterface(InterfaceHandler handler, bool networkRequired)
{
    s_wirelessScreenActive = false;  // 关闭推流界面
    setAppInterfaceNetworkRequired(networkRequired);  // 设置应用界面联网声明
    setCurrentInterface(handler);  // 设置当前界面处理函数
}

// 退出应用界面（应用主动退出），回到"来时的菜单"
void exitAppInterface(uint32_t delayMs)
{
    // 弹出进入本应用时压入的菜单上下文
    if (s_menuHistoryDepth > 0) {  // 历史栈有东西说明可以返回之前来的菜单
        const MenuHistoryEntry& e = s_menuHistory[--s_menuHistoryDepth];  // 弹栈
        s_menuContext.currentMenu = e.menu;
        s_menuContext.menuCursor = e.menuCursor;
        s_menuContext.scrollOffset = e.scrollOffset;
        s_menuContext.isDisplayNeedsUpdate = true;
    }
    clearCurrentInterface();  // 清除当前界面，退出应用回菜单
    globalButtonDelay(delayMs);  // 按键延时避免期间响应
}

// "中键退出应用"的通用处理器（应用主动退出）
bool appHandleCenterExit(uint32_t debounceMs, uint32_t delayMs)
{
    if (!isButtonReadyToRespond(BTN_CENTER, debounceMs)) {return false;}  // 中键是否按下
    exitAppInterface(delayMs);  // 按下中键就退出应用界面
    return true;
}

// "左右键调数值"的通用处理器——应用里按左/右键增减一个值
// value = 要改的值（引用传递——直接改调用者的变量）、minValue/maxValue = 范围、step = 每次步进多少、debounceMs = 去抖间隔
// 调亮度、调音量、调时间会使用这个函数
bool appHandleLeftRightStep(int& value, int minValue, int maxValue, int step, uint32_t debounceMs)
{
    // 检查参数是否有效
    if (maxValue < minValue) {return false;}
    if (step <= 0) {step = 1;}  // 步进不能为 0 或负数

    int next = value;  // 临时变量
    // 左键按了 + 还能减，就减少 step 个，但是减之后再判断是否在规定范围内
    if (isButtonReadyToRespond(BTN_LEFT, debounceMs) && value > minValue) {
        next = (value - step < minValue) ? minValue : (value - step);
    }
    // 右键按了 + 还能加，就增加 step 个，但是加之后再判断是否在规定范围内
    else if (isButtonReadyToRespond(BTN_RIGHT, debounceMs) && value < maxValue) {
        next = (value + step > maxValue) ? maxValue : (value + step);
    }

    // 使用临时变量和传入参数比对，发现值没变，说明没按到键/到边界了
    if (next == value) {return false;}  
    // 值变了，更新值
    value = next;
    buzzerPlayNavigateSound();  // 播放导航音效
    return true;
}

// 应用是否需要周期性运行（根据时间间隔）
// lastRunMs = 上次执行时刻（引用传递——函数会更新它）、intervalMs = 间隔多久
bool appShouldRunPeriodic(uint32_t& lastRunMs, uint32_t intervalMs)
{
    const uint32_t now = nowMs();  // 获取当前时间
    // 如果间隔为 0，或者当前时间 - 上次执行时间 >= 间隔，说明需要运行
    if (intervalMs == 0 || static_cast<uint32_t>(now - lastRunMs) >= intervalMs) {
        lastRunMs = now;  // 更新上次执行时间
        return true;  // 返回 true 表示需要运行
    }
    return false;
}


// 应用联网声明
// 设置当前应用是否需要联网
void setAppInterfaceNetworkRequired(bool required)
{
    s_appInterfaceNetworkRequired = required;
}

// 恢复联网默认值
void resetAppInterfaceNetworkRequiredToDefault()
{
    s_appInterfaceNetworkRequired = kAppInterfaceDefaultNetworkRequired;
}

// 获取当前应用是否需要联网
bool isAppInterfaceNetworkRequired(){return s_appInterfaceNetworkRequired;}


// 菜单树注册与任务启动
void menuRegisterTree(const Menu* menus, int menuCount, MenuState rootState)
{
    s_menus = menus;          // 菜单数组
    s_menuCount = menuCount;  // 菜单数量
    s_rootState = rootState;  // 根菜单（从哪个开始）
    // 三个全局变量存档
    s_menuContext.currentMenu = rootMenu();  // 当前菜单 = 根菜单（主菜单）——开机从这里开始显示
    s_menuContext.menuCursor = 0;   // 光标归零
    // 根菜单是主菜单 → -1（显示状态栏）；不是 → 0（从第一项开始）
    s_menuContext.scrollOffset = (rootState == MENU_MAIN) ? -1 : 0;
    s_menuContext.isDisplayNeedsUpdate = true;  // 初始显示需要更新
}

// 初始化菜单
void initMenu()
{
    if (s_menus == nullptr) {  // 没有菜单树，不能初始化
        LOG_MENU_ERROR("initMenu: menuRegisterTree() must be called first");
        return;
    }

    statusBarRendererInit();  // 初始化状态栏
    // 创建菜单任务
    xTaskCreatePinnedToCore(menuTask, "_menuTask", kMenuTaskStack, nullptr,
                            kMenuTaskPriority, &s_menuTaskHandle, kMenuTaskCore);
}


// 每帧处理
void handleMenuInterface()
{
    syncMenuNavigationState();  // 校正菜单状态——光标钳位、偏移合法、滚动跟随光标（打包→算法→拷回）

    // 显示菜单项
    // 菜单变了（光标移了/切菜单了） 或者 状态栏变了（WiFi/电量/时间变了）
    if (s_menuContext.isDisplayNeedsUpdate || checkStateChanges()) {
        displayMenu(s_menuContext.currentMenu, s_menuContext.scrollOffset);  // 显示新菜单
        s_menuContext.isDisplayNeedsUpdate = false;  // 标记为不需要更新
    }

    // 只处理一个键：一次循环最多响应一次输入
    // 读一个按键（轮询 + 去抖）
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


// 返回键请求 / 无线显示界面 / 状态查询
// 只发请求（内部置位），由 _menuTask 消费执行
void menuHandleBackAction(){s_menuBackRequested = true;}

// 进入"无线推流界面"
void enterWirelessScreenInterface()
{
    LOG_MENU_INFO("Entering Wireless Screen");
    s_inMenuMode = false;           // 退出菜单模式
    s_wirelessScreenActive = true;  // 进入无线推流界面

    if (!wifiLinkIsConnected()) {  // WiFi未连接
        // 回滚状态：不能留在"已进入无线推流界面"的状态里
        s_inMenuMode = true;
        s_wirelessScreenActive = false;
        lcdText("WiFi Not Connected", 1);
        lcdText("Use Serial: wifi set", 2);
        LOG_MENU_INFO("WiFi not connected, use serial to configure");
        return;
    }

    tcpStreamStart();  // 启动推流服务器
    LOG_MENU_INFO("Wireless screen ensured TCP server on port %d", kWirelessScreenPort);

    WifiCredentials creds;  // 读 WiFi 名字
    const std::string ssid = wifiLinkLoadCredentials(creds) ? creds.ssid : std::string();

    char ipBuf[16] = "?.?.?.?";  // ip存放缓冲区
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");  // 获取WiFi接口句柄
    esp_netif_ip_info_t ipInfo{}; // 获取WiFi接口的IP信息
    if (netif != nullptr && esp_netif_get_ip_info(netif, &ipInfo) == ESP_OK) {
        snprintf(ipBuf, sizeof(ipBuf), IPSTR, IP2STR(&ipInfo.ip));  // 格式化IP地址
    }

    lcdText("SSID:" + ssid, 1);
    lcdText("IP:" + std::string(ipBuf), 2);
}

// 查询是否在菜单模式
bool menuIsInMenuMode(){return s_inMenuMode;}

// 查询是否在无线推流界面
bool menuIsWirelessScreenActive(){return s_wirelessScreenActive;}