#include "about.h"

#include <string>

#include "button.h"
#include "lcd_driver.h"
#include "menu.h"

#include "apps_internal.h"

// 版本信息宏：由版本脚本注入，缺失时使用固定回退值（T7 再接版本脚本）
#ifndef PROJECT_VERSION
#define PROJECT_VERSION "1.1.0"
#endif
#ifndef BUILD_VERSION
#define BUILD_VERSION "dachuang-r1"
#endif
#ifndef BUILD_TIMESTAMP
#define BUILD_TIMESTAMP "2026-08-17"
#endif

namespace {

// 内部界面处理函数：仅作为 enterAppInterface 的函数指针注册到状态机，
// 前置声明供 enter* 在定义前取函数指针
void handleBuildInfoInterface();
void handleAboutProjectInterface();
void handleAboutMeInterface();

struct AboutPage {
    const char* line1;
    const char* line2;
};

const AboutPage aboutMePages[] = {
    {"TODO", "Fill in later"},
};

const AboutPage aboutProjectPages[] = {
    {"ESP32-S3 1602", "Dachuang v1.1"},
    {"ESP32-S3", "N16R8 16MB"},
    {"Features:", "Wireless LCD"},
    {"WiFi Config", "Serial CLI"},
    {"Render", "Diff 80+ FPS"},
    {"Protocol", "AA55 TCP"},
    {"Power", "3-level PM"},
    {"Libraries:", "RMT"},
    {"esp_adc", "LEDC"},
};

int s_aboutCurrentPage = 0;
bool s_aboutIsNewPage = true;

void s_aboutHandleNavigation(int totalPages)
{
    if (appHandleCenterExit()) {
        return;
    }

    if (totalPages <= 0) {
        return;
    }

    if (appHandleLeftRightStep(s_aboutCurrentPage, 0, totalPages - 1)) {
        s_aboutIsNewPage = true;
    }
}

} // namespace

namespace {

void handleBuildInfoInterface()
{
    appHandleCenterExit();
}

void handleAboutMeInterface()
{
    const int totalPages = static_cast<int>(sizeof(aboutMePages) / sizeof(aboutMePages[0]));
    if (s_aboutIsNewPage) {
        lcdText(aboutMePages[s_aboutCurrentPage].line1, 1);
        lcdText(aboutMePages[s_aboutCurrentPage].line2, 2);
        s_aboutIsNewPage = false;
    }
    s_aboutHandleNavigation(totalPages);
}

void handleAboutProjectInterface()
{
    const int totalPages = static_cast<int>(sizeof(aboutProjectPages) / sizeof(aboutProjectPages[0]));
    if (s_aboutIsNewPage) {
        lcdText(aboutProjectPages[s_aboutCurrentPage].line1, 1);
        lcdText(aboutProjectPages[s_aboutCurrentPage].line2, 2);
        s_aboutIsNewPage = false;
    }
    s_aboutHandleNavigation(totalPages);
}

} // namespace

void enterBuildInfoInterface()
{
    enterAppInterface(handleBuildInfoInterface, false);
    globalButtonDelay(FIRST_TIME_DELAY);
    std::string ver = std::string(PROJECT_VERSION) + "  " + BUILD_VERSION;
    lcdText(ver, 1);
    lcdText(BUILD_TIMESTAMP, 2);
}

void enterAboutMeInterface()
{
    s_aboutCurrentPage = 0;
    s_aboutIsNewPage = true;
    enterAppInterface(handleAboutMeInterface, false);
    globalButtonDelay(FIRST_TIME_DELAY);
}

void enterAboutProjectInterface()
{
    s_aboutCurrentPage = 0;
    s_aboutIsNewPage = true;
    enterAppInterface(handleAboutProjectInterface, false);
    globalButtonDelay(FIRST_TIME_DELAY);
}
