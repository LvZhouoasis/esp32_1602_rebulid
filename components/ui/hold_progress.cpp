#include "ui/hold_progress.h"

#include <cstdio>

#include "lcd_driver.h"

namespace {

// 进度条的 6 级"填充块"图案（一个点阵的图案）
const uint8_t kProgressGlyphs[6][8] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},  /* 全空，0格 */
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10},  /* 一列，1/5格 */
    {0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18},  /* 2列，2/5格*/
    {0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C},  /* 3列，3/5格*/
    {0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E},  /* 4列，4/5格*/
    {0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F}   /* 5列，满格 */
};

// 把进度条图案写进CGRAM的5个槽
void prepareProgressGlyphs() {
    for (int slot = 0; slot <= 5; ++slot) {
        lcdCreateChar(slot, kProgressGlyphs[slot]);
    }
}

// 文字对齐到 16 字符
void fitToLcdLine(const char* src, char out[17]) {
    if (src == nullptr) {src = "";}
    snprintf(out, 17, "%-16.16s", src);  // 不管src多长多短，out里都是刚好16字符（短了补空格、长了截断）
}

} // namespace

void renderHoldProgressBar(const char* title, uint8_t percent) {
    if (percent > 100) {percent = 100;}  // 钳位到 100

    char line1[17];
    fitToLcdLine(title, line1);  // 裁剪/补空格到 16 字符
    lcdText(line1, 1);  // 显示

    prepareProgressGlyphs();  // 把 6 个填充块写进 CGRAM 槽 0~5

    const int barSlots = 16;   // 16 格（一整行）
    const int cellCols = 5;    // 每格 5 列像素
    const int gapCols = 1;     // 格间隔 1 列（图案本身有 1 列留白）
    const int totalVirtualCols = barSlots * cellCols + (barSlots - 1) * gapCols;  // 总"虚拟像素列数"
    // 进度条把屏幕一行拆成 95 个"像素位置"（每格 5 列 + 间隔），用填充块的 6 种粒度（0~5 列）拼出平滑效果
    const int filledVirtualCols = (percent * totalVirtualCols) / 100;  // 算出当前百分比对应的虚拟列数

    lcdSetCursor(16);   // 光标跳到第二行开头
    for (int slot = 0; slot < barSlots; ++slot) {
        // 以每一个槽作为单位，看需要填充几列，然后使用对应列数的图案填充这个槽
        const int cellStart = slot * (cellCols + gapCols); // 槽位移动
        int fillInCell = filledVirtualCols - cellStart;  // 计算这个格子需要填充几列
        if (fillInCell < 0) fillInCell = 0;  // 负数：说明这个槽没有被填充，直接用空格填充
        if (fillInCell > cellCols) fillInCell = cellCols;  // 溢出：虚拟列数大于一个槽的列就说明这个槽是全部填充的，直接使用槽的列就行

        if (fillInCell == 0) {lcdDisChar(' ');}  // 空槽：用空格填充
        else {lcdDisCustom(fillInCell);}  // 非空槽：用对应列数的填充块图案填充
    }
}