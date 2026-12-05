#include "apps.h"

#include "menu.h"

#include "about.h"
#include "clock.h"
#include "pomodoro.h"
#include "setting.h"

namespace {

// 主菜单（大创精简版：去掉天气、Bad Apple）
const MenuItem mainMenuItems[] = {
    {"Wireless Screen",     enterWirelessScreenInterface, MENU_NONE},
    APP_MENU_ITEM("Clock",     enterClockInterface, false),
    APP_MENU_ITEM("Pomodoro",  enterPomodoroInterface, false),
    {"Settings",            nullptr, MENU_SETTINGS},
    {"About",               nullptr, MENU_ABOUT}
};

// 设置菜单（去掉 Web Setting、Auto Bright、Reset fuel IC）
const MenuItem settingsMenuItems[] = {
    {"WiFi Config",     nullptr, MENU_WIFI_CONFIG},
    {"Sound FX",        _toggleSoundEffects, MENU_NONE},
    {"Brightness",      enterBrightnessInterface, MENU_NONE},
    {"Battery info",    enterBatteryInfoInterface, MENU_NONE},
    {"Reboot",          _rebootSystem, MENU_NONE},
    {"Return",          nullptr, MENU_MAIN}
};

// WiFi 配置菜单
const MenuItem wifiConfigMenuItems[] = {
    {"connect Info",    enterConnectInfoInterface, MENU_NONE},
    {"Reset Wifi",      _resetWifi, MENU_NONE},
    {"Return",          nullptr, MENU_SETTINGS}
};

// 关于菜单
const MenuItem aboutMenuItems[] = {
    {"Build info",      enterBuildInfoInterface, MENU_NONE},
    {"About me",        enterAboutMeInterface, MENU_NONE},
    {"About Project",   enterAboutProjectInterface, MENU_NONE},
    {"Return",          nullptr, MENU_MAIN}
};

// 全量菜单注册表（按 MenuState 枚举序排列）
const Menu allMenus[] = {
    /* MENU_MAIN */ { mainMenuItems, static_cast<int>(sizeof(mainMenuItems) / sizeof(MenuItem)) },
    /* MENU_SETTINGS */ { settingsMenuItems, static_cast<int>(sizeof(settingsMenuItems) / sizeof(MenuItem)) },
    /* MENU_WIFI_CONFIG */ { wifiConfigMenuItems, static_cast<int>(sizeof(wifiConfigMenuItems) / sizeof(MenuItem)) },
    /* MENU_ABOUT */ { aboutMenuItems, static_cast<int>(sizeof(aboutMenuItems) / sizeof(MenuItem)) },
};

}  // namespace

void appsRegisterMenus()
{
    menuRegisterTree(allMenus, static_cast<int>(sizeof(allMenus) / sizeof(allMenus[0])), MENU_MAIN);
}
