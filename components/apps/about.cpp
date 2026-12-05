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

// 屏幕一页显示的内容
struct AboutPage {
    const char* line1;
    const char* line2;
};

// 关于我（作者信息暂时置空）
const AboutPage aboutMePages[] = {
    {"TODO", "Fill in later"},
};

// 关于项目（项目信息暂时置空）
const AboutPage aboutProjectPages[] = {
    {"ESP32-S3 1602", "Dachuang v1.1"},
    {"ESP32-S3", "N16R8 16MB"},
    {"Features:", "Wireless LCD"},
    {"WiFi Config", "Serial CLI"},
    {"Render", "Diff 80+ FPS"},
    {"Protocol", "AA55 TCP"},
    {"Power", "3-level PM"},
    {"Libraries:", "FastLED"},
    {"ArduinoJson", "esp_adc_cal"},
};

int s_aboutCurrentPage = 0;    // 当前第几页
bool s_aboutIsNewPage = true;  // 是否换了新页

// "关于"页面的翻页处理器——中键退出、左右翻页（totalPages = 总页数）
void s_aboutHandleNavigation(int totalPages)
{
    if (appHandleCenterExit()) {return;}  // 中键按了退出
    if (totalPages <= 0) {return;}  // 没有页面就返回
    // 左右键翻页
    if (appHandleLeftRightStep(s_aboutCurrentPage, 0, totalPages - 1)) {s_aboutIsNewPage = true;}
}

} // namespace

// 进入构建信息界面
void enterBuildInfoInterface()
{
    enterAppInterface(handleBuildInfoInterface, false);  // 进入应用界面（帧处理函数 = handleBuildInfoInterface，不需要联网声明）
    globalButtonDelay(FIRST_TIME_DELAY);  // 等待按钮稳定
    std::string ver = std::string(PROJECT_VERSION) + "  " + BUILD_VERSION;
    lcdText(ver, 1);  // 屾示版本信息
    lcdText(BUILD_TIMESTAMP, 2);  // 显示构建时间
}

// 构建页面的处理函数，其实就是直接识别中键有无按下然后退出
void handleBuildInfoInterface(){appHandleCenterExit();}

// 进入"关于我"页面
void enterAboutMeInterface()
{
    s_aboutCurrentPage = 0;   // 页码归零——从第 1 页开始（每次进入都是）
    s_aboutIsNewPage = true;  // 标记"新页面"
    enterAppInterface(handleAboutMeInterface, false);  // 进入应用界面（帧处理函数 = handleAboutMeInterface，不需要联网声明）
    globalButtonDelay(FIRST_TIME_DELAY);  // 等待按钮稳定
}

// "关于我"页面的帧处理
void handleAboutMeInterface()
{
    // 算总页数（sizeof(整个数组) ÷ sizeof(一个元素) = 元素个数）
    const int totalPages = static_cast<int>(sizeof(aboutMePages) / sizeof(aboutMePages[0]));
    // 如果是新页面，刷新显示
    if (s_aboutIsNewPage) {
        lcdText(aboutMePages[s_aboutCurrentPage].line1, 1);
        lcdText(aboutMePages[s_aboutCurrentPage].line2, 2);
        s_aboutIsNewPage = false; // 清除标记
    }
    s_aboutHandleNavigation(totalPages);  // 处理翻页
}

// 关于项目页面的进入
void enterAboutProjectInterface()
{
    s_aboutCurrentPage = 0;    // 页码归零
    s_aboutIsNewPage = true;   // 标记首帧要画
    enterAppInterface(handleAboutProjectInterface, false);  // 切到项目页的帧处理
    globalButtonDelay(FIRST_TIME_DELAY);  // 消抖 200ms
}

// 关于项目页面的帧处理
void handleAboutProjectInterface()
{
    // 算项目页总页数
    const int totalPages = static_cast<int>(sizeof(aboutProjectPages) / sizeof(aboutProjectPages[0]));
    if (s_aboutIsNewPage) {
        lcdText(aboutProjectPages[s_aboutCurrentPage].line1, 1);
        lcdText(aboutProjectPages[s_aboutCurrentPage].line2, 2);
        s_aboutIsNewPage = false;
    }
    s_aboutHandleNavigation(totalPages);  // 处理翻页
}

