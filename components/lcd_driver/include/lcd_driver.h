#pragma once

#include <cstdint>
#include <string>


#define CMD 0
#define CHR 1

extern int lcdCursor;   // 当前 LCD 光标位置
extern int brightness;  // 当前背光亮度（0~255），初始为最大亮度

struct LcdConfig {
    int rs = 1;   // 寄存器选择引脚
    int e = 2;    // 使能引脚
    int d4 = 3;   // 数据线 D4
    int d5 = 4;   // 数据线 D5
    int d6 = 5;   // 数据线 D6
    int d7 = 6;   // 数据线 D7
    int bla = 7;  // 背光引脚（LEDC PWM）
    int ctl = 18; // 对比度控制引脚（LEDC PWM）
};

void lcdInit(const LcdConfig& cfg = {});  // 初始化：配 GPIO + 发 HD44780 初始化序列

void setLcdBrightness(uint8_t duty);  // 设置背光亮度（0~255）

void changeBrightness(int delta);  // 改变背光亮度（±delta，防越界）

void lcdReconfigPwmForLightSleep(); // 把 PWM 时钟切到 RC_FAST（light sleep 兼容）

void lcdText(const std::string& ltext, int line); //在指定行（1/2）显示一行文字，自动补空格

void lcdResetCursor(); // 重置光标位置到 0

void lcdClear(); // 清屏

void lcdSetCursor(int changecursor); // 设置光标位置0~31

void lcdDisChar(char text); // 光标处显示一个字符，光标自动后移

void lcdPrint(const std::string& s);  // 连续显示字符串

void lcdPrint(const char* s);   // 重载连续显示字符串

void lcdCreateChar(int slot, const uint8_t data[8]);  // 手动指定槽位写点阵

int lcdCreateCharAuto(const uint8_t data[8]);  // 自动分配槽位并立即显示，返回槽号

void lcdResetCharSlot();  // 重置自动槽位计数器

void lcdDisCustom(int index);  // 显示自定义字符

// 差分渲染（核心）
uint8_t lcdRenderDiff(const uint8_t ddram32[32], const uint8_t cgram8x8[8][8], const bool cgramUsed[8]); // 差分刷新整屏的核心（返回更新的单元格数）

void lcdPushOverlayFrame();  // 保存帧（深睡模式）

void lcdPopOverlayFrame();  // 恢复帧 （深睡模式）
