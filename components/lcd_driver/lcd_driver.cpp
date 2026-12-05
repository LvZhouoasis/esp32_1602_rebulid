#include "lcd_driver.h"

#include <cstring>
#include <string>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "logger.h"
#include "soc/gpio_struct.h"

int lcdCursor = 0; // 当前光标位置，全局变量 0~31

int brightness = 0; // 默认亮度

namespace {

// LCD 渲染互斥锁：防止 scanButtonsTask / _menuTask / loopTask 并发写 GPIO
SemaphoreHandle_t s_lcdMutex = nullptr;  // 初始化的时候会创建锁，这个是存放的变量

// 互斥锁的进出操作封装成两个小工具
// 上锁工具
void _lcdLock()   { if (s_lcdMutex) xSemaphoreTake(s_lcdMutex, portMAX_DELAY); }  // 拿锁

// 解锁工具
void _lcdUnlock() { if (s_lcdMutex) xSemaphoreGive(s_lcdMutex); }  // 释放锁

// 引脚配置与快速 GPIO 预计算掩码（lcdInit 时填充）
LcdConfig s_cfg;
uint32_t s_maskE = 0;        // E 引脚位掩码
uint32_t s_maskData = 0;     // D4~D7 合并掩码
uint32_t s_nibbleToBits[16]; // 4-bit 半字节值

// CGRAM自定义字符槽位自动管理
int currentCharSlot = 0; // 当前自动分配的槽位 (0~7)

/*constexpr = 编译期就算出结果的常量，区别于宏只是文本替换在预处理阶段展开来再编译，constexpr 是在编译期算出来的，编译器可以理解这是个值*/
// HD44780 内存布局的三个常量——屏幕的"几何尺寸"
constexpr uint8_t LCD_DDRAM_SIZE = 32;  // 屏幕共 32 个显示位置（16 列 × 2 行），每个位置占 DDRAM 一个字节
constexpr uint8_t LCD_CGRAM_SLOTS = 8;  // 自定义字符槽位数（0~7，刚讲过的画格子）
constexpr uint8_t LCD_CGRAM_ROWS = 8;   // 	每个自定义字符的点阵行数（5×8 像素，每行一个字节）

// PWM 参数：5kHz / 8-bit
constexpr uint32_t kPwmFreq = 5000;  //PWM 频率：每秒开关 5000 次
constexpr uint32_t kPwmResolutionBits = 8; // PWM 分辨率：占空比分 2⁸ = 256 档（0~255）
constexpr uint32_t kPwmMaxDuty = (1u << kPwmResolutionBits) - 1;  // 最大占空比值 = 100% 亮度
/*
用位移公式表达"8 位的最大值"，以后改分辨率（比如 10 位）只改 kPwmResolutionBits 一处，kPwmMaxDuty 自动跟着变（10 位 → 1023）。写死 255 的话，两处数字要人肉同步，容易漏。
1u << 8  = 256    （二进制: 1 0000 0000，第 8 位为 1）
256 - 1  = 255    （二进制: 0 1111 1111，低 8 位全 1）
*/
// 差分刷新缓存
struct LcdFrameState {
    bool valid;  // 快照是否有效（	防止恢复"空快照"（从未存过就弹出）
    uint8_t ddram[LCD_DDRAM_SIZE];  // 放32个位置各显示的字符
    uint8_t cgram[LCD_CGRAM_SLOTS][LCD_CGRAM_ROWS];  // 8 个自定义字符的点阵图案
    bool cgramUsed[LCD_CGRAM_SLOTS]; // 记录哪些槽位本帧在用
};

// 当前硬件状态（上次成功渲染的状态）lcdRenderDiff 渲染成功后更新
LcdFrameState s_hwFrame = {
    false,
    {
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20
    },
    {{0}},
    {false}
};

// 目标状态：上层想要显示的内容（由上层调用 lcdRenderDiff 更新）
LcdFrameState s_pendingFrame = {
    false,
    {
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20
    },
    {{0}},
    {false}
};

// 叠加显示时的备份状态（用于保存被叠加覆盖的内容，以便恢复）
LcdFrameState s_overlayBackupFrame = {
    false,
    {
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20
    },
    {{0}},
    {false}
};
/*
push 保存
s_overlayBackupFrame = s_hwFrame        ← 屏幕内容拍照
s_overlayBackupCursor = lcdCursor        ← 光标位置拍照
s_overlayBackupValid = true              ← 盖章"有货"

pop 恢复
if (!s_overlayBackupValid) return;       ← 没货就走人
把 s_overlayBackupFrame 恢复上屏          ← 内容复原
lcdSetCursor(s_overlayBackupCursor);    ← 光标复原
s_overlayBackupValid = false;            ← 用完作废
*/
int s_overlayBackupCursor = 0;   // 盖布前光标的位置（pop恢复时把光标也送回原位）
bool s_overlayBackupValid = false;  // 备份有效标志（没push过就pop→拒绝恢复垃圾）

// 前置声明
void _gpioWrite(int data, int mode);  // 底层"发一个字节"函数
// 不上锁的差分核心
uint8_t _lcdRenderDiffUnlocked(const uint8_t ddram32[32], const uint8_t cgram8x8[8][8], const bool cgramUsed[8]);
/*
lcdRenderDiff(...)是暴露给外部使用的带锁的差分渲染函数，
但是在内部还有别的路径也要做差分渲染（比如 overlay 恢复）
那些场景里调用者已经拿着锁了，如果再调用自带锁的lcdRenderDiff会重复上锁死锁，导致程序崩溃
所以设计就是把不带锁的可以单独搞成函数，然后lcdRenderDiff里上锁调用这个_lcdRenderDiffUnlocked（核心复用，又可以单独拿出来使用）
*/

// 把一张 5×8 的小图存进 LCD 芯片的第 N 号自定义字符槽
void _writeCgramSlot(uint8_t slot, const uint8_t data[LCD_CGRAM_ROWS]) 
{
    if (slot >= LCD_CGRAM_SLOTS || data == nullptr) return; // 防越界/空指针
    // 0x40 是命令前缀
    //每个槽位的地址是：基址 + 槽位号 * 8（也就是左移 3 位）
    int cgramAddr = 0x40 | (slot << 3);
    _gpioWrite(cgramAddr, CMD);  // 发送地址设置命令
    for (uint8_t i = 0; i < LCD_CGRAM_ROWS; ++i) {
        _gpioWrite(data[i], CHR);  
        // 每个字节 = 自定义字符的一行像素（CHR 模式 = 这是要显示的数据）
    }
}

// 判断是否是自定义字符
/* 
0~7 是自定义字符（CGRAM 槽位编号）显示时画的是我画的点阵图案，8以上是普通字符 
判断是不是自定义字符的原因是因为0到7这8个槽位是自定义字符，
但是8个位置其实不够用，有些槽位需要复用显示一个其他的自定义字符
而大于8的字符都是普通字符，直接显示，一般不会不变化，也就是绑死在某个位置（码）
而DDRAM就是比较这个位置，也就是码来确定当前字符有没有改变的，码没变就是显示字符没变
但是对于CGRAM，码没变，但是显示的字符可能会改变（同一个槽位的字符被改变了）
所以就需要进一步去CGRAM里判断自定义字符是否有改变，而不是像普通字符一样直接比较码
*/
bool _isCustomCode(uint8_t code) {return code <= 7;}  // 是自定义的就返回true

// 屏幕32格是按照0-15第一行，16-31第二行，但是两行的地址却不是连续的
/*
DDRAM地址:  0x00 0x01 ... 0x0F  0x40 0x41 ... 0x4F
                                ↑
                          跳到 0x40，不是 0x10！
*/
// 光标移到屏幕的指定位置
void _setHardwareCursor(uint8_t pos) 
{
    if (pos >= LCD_DDRAM_SIZE) return;  // 大于32非法输入直接返回

    const uint8_t col = pos % 16;  // 列号（一行16个，余出来的刚好对应第二行的列）
    const uint8_t rowBase = (pos < 16) ? 0x00 : 0x40;  // 行基址选择（两行不一样）
    _gpioWrite(0x80 | (rowBase + col), CMD);  // 发送地址设置命令（基址 + 列号）
}

// 在指定光标的位置画一个字符（真正上屏画字符的函数）
void _writeCharAt(uint8_t pos, uint8_t code) 
{
    if (pos >= 32) return;
    _setHardwareCursor(pos);  // 光标挪到第 pos 格
    _gpioWrite(static_cast<int>(code), CHR);  // 写入字符码
}

// 往"目标帧"里塞内容——把图案或字符的码填进DDRAM，让草稿帧积累
void _queueCharAt(uint8_t pos, uint8_t code) 
{
    if (pos >= LCD_DDRAM_SIZE) return;
    s_pendingFrame.ddram[pos] = code; 
    // 把要写的先积累登记到到s_pendingFrame后续直接一次性全部差分处理
}

// 统计"哪些自定义槽被用到了"
void _rebuildPendingCgramUsageFromDdram() 
{
    // 只做并集：保留 lcdCreateChar 预载的 used 标记（显式预载即视为 used），
    // 再并入 DDARM 实际引用的槽位。先清零会把预载槽漏写进硬件。
    for (uint8_t pos = 0; pos < LCD_DDRAM_SIZE; ++pos) {
        const uint8_t code = s_pendingFrame.ddram[pos];  // 循环遍历每个位置的码
        if (_isCustomCode(code)) {  // 如果是自定义字符
            s_pendingFrame.cgramUsed[code] = true;  // 标记这个code的槽为已使用
        }
    }
}

// 差分渲染上屏
uint8_t _flushPendingFrame() 
{
    _rebuildPendingCgramUsageFromDdram();  // 统计哪些自定义槽被用到了
    return _lcdRenderDiffUnlocked(s_pendingFrame.ddram, s_pendingFrame.cgram, s_pendingFrame.cgramUsed);  // 差分渲染
}

// 触发E引脚（快速寄存器直写保持时序）
void _triggerE() 
{
    esp_rom_delay_us(3);     // 先稳 3µs（数据线上电平建立好）
    GPIO.out_w1ts = s_maskE; // 触发 E 引脚（高电平）
    esp_rom_delay_us(3);     // 保持高 3µs（脉冲宽度够芯片识别）
    GPIO.out_w1tc = s_maskE; // E 拉低 ← 下降沿！芯片在这一瞬锁存数据
    esp_rom_delay_us(3);     // 再稳 3µs（收尾）
}

// 写入一个数据或指令（4-bit GPIO 直写）
void _gpioWrite(int data, int mode) 
{
    // 设定模式(指令/字符)
    gpio_set_level(static_cast<gpio_num_t>(s_cfg.rs), mode);  // 设置RS的模式（命令或数据）

    // 先把 D4~D7 &上GPIO.out，四位清零（其他位原样保留）
    // 再 | 运算把该高的数据位补上
    // 将Data8位分成高低四位进行写入
    // 前四位
    GPIO.out = (GPIO.out & ~s_maskData) | s_nibbleToBits[(data >> 4) & 0x0F];
    _triggerE();  // 触发 E 引脚读取D4到D7的四位数据

    // 后四位
    GPIO.out = (GPIO.out & ~s_maskData) | s_nibbleToBits[data & 0x0F];  
    _triggerE();

    // HD44780 指令执行时间：普通指令/数据写入约 37us，清屏/归位需约 1.52ms。
    if (mode == CMD && (data == 0x01 || data == 0x02)) {esp_rom_delay_us(1600);}
    else {esp_rom_delay_us(40);}
}

/*
ledc_set_duty / ledc_update_duty 都是 ESP-IDF LEDC 驱动的官方 API（driver/ledc.h）
LEDC：LED Controller——ESP32 内置的 PWM 发生器硬件外设，本质是其实是通用 PWM
PWM 控制的是三极管的导通程度：
PWM 高电平 → 三极管导通 → 电流流过背光 LED → 亮
PWM 低电平 → 三极管截止 → 无电流 → 灭
占空比（duty）= 高电平时间占比 = 亮度。占空比越高，亮度越亮
硬件自己持续输出方波，不需要 CPU 干预
设一次 duty，芯片一直按这个亮度闪着（频率太快肉眼看不出闪，只感觉亮度）。
*/
// 设置背光亮度（0~255）不带互斥锁的内核函数
void _setLcdBrightnessUnlocked(uint8_t duty) 
{
    if (duty > kPwmMaxDuty) duty = kPwmMaxDuty;  // 大于255就设为255
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);  // 告诉ledc占空比改成 duty（设置未生效）
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);  // 更新占空比（生效）
    if (brightness != duty) {brightness = duty;} // 同步全局变量记录当前亮度
}

// 改变背光亮度（±delta，防越界）
void _changeBrightnessUnlocked(int delta) 
{
    brightness += delta;  // 改变亮度
    if (brightness < 0) brightness = 0;   // 小于0按0算
    if (brightness > 255) brightness = 255;  // 大于255按255算
    _setLcdBrightnessUnlocked(static_cast<uint8_t>(brightness));  // 设置背光亮度
}

// 初始化 LCD 对比度 PWM（LEDC）
void _initLcdContrastPwm(uint8_t initialDuty = 128) 
{
    ledc_timer_config_t timerCfg = {};  // 清零定时器配置（PWM 的心跳）
    timerCfg.speed_mode = LEDC_LOW_SPEED_MODE;  // 低速模式
    timerCfg.duty_resolution = static_cast<ledc_timer_bit_t>(kPwmResolutionBits);  // 设置分辨率，kPwmResolutionBits是上面定义的全局变量，表示 8 位，占空比 0~255 档
    timerCfg.timer_num = LEDC_TIMER_1;  // 用1号定时器（背光用 0 号，对比度用 1 号，各管各的）
    timerCfg.freq_hz = kPwmFreq;  // 频率 5kHz
    timerCfg.clk_cfg = LEDC_AUTO_CLK;  // 时钟源自动选
    esp_err_t err = ledc_timer_config(&timerCfg);  // 配置定时器
    if (err != ESP_OK) {LOG_LCD_ERROR("contrast timer config failed: %d", static_cast<int>(err));}

    ledc_channel_config_t chCfg = {};  // 清零通道配置（PWM 的输出）
    chCfg.gpio_num = s_cfg.ctl;   // 对比度控制引脚 s_cfg.ctl（18）
    chCfg.speed_mode = LEDC_LOW_SPEED_MODE;  // 低速模式
    chCfg.channel = LEDC_CHANNEL_2;  // 用2号通道，背光/对比度各占一个
    chCfg.timer_sel = LEDC_TIMER_1;  // 挂载到 1 号定时器（吃它的 5kHz 节拍）
    chCfg.duty = initialDuty;   // 初始占空比为（128=50%）
    chCfg.hpoint = 0;  // 波形从周期的第 0 拍开始拉高（不用管，0 就行）
    chCfg.sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE; // light sleep 期间保持 PWM 输出
    err = ledc_channel_config(&chCfg);
    if (err != ESP_OK) {LOG_LCD_ERROR("contrast channel config failed: %d", static_cast<int>(err));}
}

// 初始化 LCD 背光 PWM（LEDC）
void _initLcdBacklightPwm(uint8_t initialDuty = 255)
{
    ledc_timer_config_t timerCfg = {};  // 清零定时器配置（PWM 的心跳）
    timerCfg.speed_mode = LEDC_LOW_SPEED_MODE;  // 低速模式
    timerCfg.duty_resolution = static_cast<ledc_timer_bit_t>(kPwmResolutionBits);  // 设置分辨率，kPwmResolutionBits是上面定义的全局变量，表示 8 位，占空比 0~255 档
    timerCfg.timer_num = LEDC_TIMER_0;  // 用0号定时器（背光用 0 号，对比度用 1 号，各管各的）
    timerCfg.freq_hz = kPwmFreq;  // 频率 5kHz
    timerCfg.clk_cfg = LEDC_AUTO_CLK;  // 时钟源自动选
    esp_err_t err = ledc_timer_config(&timerCfg);  // 配置定时器
    if (err != ESP_OK) {LOG_LCD_ERROR("backlight timer config failed: %d", static_cast<int>(err));}

    ledc_channel_config_t chCfg = {};  // 清零通道配置（PWM 的输出）
    chCfg.gpio_num = s_cfg.bla;  // 背光控制引脚 s_cfg.bla（7）
    chCfg.speed_mode = LEDC_LOW_SPEED_MODE;  // 低速模式
    chCfg.channel = LEDC_CHANNEL_0;  // 用0号通道，背光/对比度各占一个
    chCfg.timer_sel = LEDC_TIMER_0;  // 挂载到 0 号定时器（吃它的 5kHz 节拍）
    chCfg.duty = initialDuty;  // 初始占空比为（255=100%）
    chCfg.hpoint = 0;  // 波形从周期的第 0 拍开始拉高（不用管，0 就行）
    chCfg.sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE; // light sleep 期间保持 PWM 输出
    err = ledc_channel_config(&chCfg);
    if (err != ESP_OK) {LOG_LCD_ERROR("backlight channel config failed: %d", static_cast<int>(err));}
}

// 光标向后移动一格
void _nextCursor()
{
    if (lcdCursor >= LCD_DDRAM_SIZE) {
        LOG_LCD_WARN("LCD cursor out of bounds: %d", lcdCursor);
        lcdCursor = LCD_DDRAM_SIZE; // 将光标设置为显示区域外
        return;
    }
    lcdCursor += 1;
}

// UTF-8 非 ASCII 字符替换为空格（大创版：移除假名映射）
std::string stripNonAscii(const std::string& text) {
    std::string result;   // 建一个空的结果字符串（成品放这）
    result.reserve(text.length());  // 预留空间（提速小技巧，免得反复扩容）
    size_t i = 0;          // 游标：当前扫到第几个字节
    while (i < text.length()) {   // 没扫完就继续
        // 到非 ASCII（首字节 ≥ 0x80）
        if (static_cast<uint8_t>(text[i]) >= 0x80) { 
            // 跳过 UTF-8 多字节序列，替换为空格
            if (static_cast<uint8_t>(text[i]) >= 0xF0) i += 4;  // 4 字节序列（emoji）→ 跳 4 个字节
            else if (static_cast<uint8_t>(text[i]) >= 0xE0) i += 3; // 3 字节（中文）→ 跳 3 个
            else if (static_cast<uint8_t>(text[i]) >= 0xC0) i += 2; // 2 字节（带音标字母）→ 跳 2 个
            else i += 1;  // 兜底：不认识的，跳 1 个
            result += ' ';  // 不管跳了几个字节，只补一个空格
        }
        // 到 ASCII 字符（首字节 < 0x80）
        else {
            result += text[i];
            i++;
        }
    }
    return result;
}

// 未加锁版本的差分渲染（内部使用）
uint8_t _lcdRenderDiffUnlocked(const uint8_t ddram32[32], const uint8_t cgram8x8[8][8], const bool cgramUsed[8])
{
    uint8_t updatedCells = 0;  // 计数器：本帧实际写了几个格子（返回值，性能统计用）
    bool slotChanged[8] = {false};  // 记录哪些CGRAM槽刚被重写
    bool effectiveUsed[8] = {false}; // 合并后的"在用名单"：外部传的cgramUsed并集DDRAM里实际引用的槽

    // 统一“槽位是否被使用”的判断：外部传入标记 + DDRAM 中实际引用。
    for (uint8_t pos = 0; pos < LCD_DDRAM_SIZE; ++pos) {
        const uint8_t code = ddram32[pos];   // 判断码是不是0-7，CGRAM的图案
        if (_isCustomCode(code)) {effectiveUsed[code] = true;} // 如果是就标记为true到时CGRAM进一步差分算法看槽位的图案有没有变化
    }
    // 把外部传入的cgramUsed合并到effectiveUsed
    if (cgramUsed != nullptr) {
        for (uint8_t slot = 0; slot < LCD_CGRAM_SLOTS; ++slot) {
            effectiveUsed[slot] = effectiveUsed[slot] || cgramUsed[slot];
        }
    }

    // 先更新本帧用到的 CGRAM 槽位（仅当点阵变化时才写）
    for (int slot = 0; slot < 8; slot++) {
        if (!effectiveUsed[slot]) continue;

        const bool needWrite = (!s_hwFrame.valid)  // 首帧从未渲染过，直接全写
            || (!s_hwFrame.cgramUsed[slot])  // 该槽上次没在用 → 硬件里可能是旧图案/空的
            || (std::memcmp(s_hwFrame.cgram[slot], cgram8x8[slot], 8) != 0);  // 图案变了 → 核心差分判断
        if (needWrite) {
            _writeCgramSlot(slot, cgram8x8[slot]);  // 图案直接写进 LCD 硬件
            std::memcpy(s_hwFrame.cgram[slot], cgram8x8[slot], 8);  // 现状同步
            slotChanged[slot] = true;  // 通知 DDRAM 层："这槽换图了，用它的格子要补画"
        }
        s_hwFrame.cgramUsed[slot] = true;  // 现状标记"这槽有有效图案"
    }

    // DDRAM 差分写入：字符码变化 or 该位置引用的自定义槽位刚被重写
    for (uint8_t pos = 0; pos < LCD_DDRAM_SIZE; pos++) {
        const uint8_t code = ddram32[pos];  // 当前位置的字符码
        const bool changed = (!s_hwFrame.valid) || (s_hwFrame.ddram[pos] != code);  // 首次渲染 → 全部当"变了"（全量写） 或者 字符码变了（核心差分判断），也标记为该帧改变了
        const bool affectedBySlot = _isCustomCode(code) && slotChanged[code];  // 如果是自定义槽位且该槽位刚被重写，也标记为该帧改变了
        // 只要有变就都要重写，包括首次渲染
        if (changed || affectedBySlot) {
            _writeCharAt(pos, code);    // 重画当前的字符码图案或者字符
            s_hwFrame.ddram[pos] = code;  // 现状同步
            if (updatedCells < 255) updatedCells++;  // 记录实际写入的格子数（返回值）用于量化优化的性能
        }
    }

    // 更新 lastCgramUsed：未使用的槽位标记为 false（下帧若再次使用可正确触发写入）
    for (int slot = 0; slot < 8; slot++) {
        if (!effectiveUsed[slot]) {s_hwFrame.cgramUsed[slot] = false;}
    }

    s_hwFrame.valid = true;  // 标记"这帧有有效内容"，首帧之后都是true了

    // 同步待渲染缓冲，保证统一差分路径与直接差分路径一致。
    // 渲染完了，不管走哪条路，s_pendingFrame 都要变成"本次渲染的源数据"用于下帧的差分渲染
    // memmove：_flushPendingFrame 路径下源与目标是同一块内存（自拷贝）
    std::memmove(s_pendingFrame.ddram, ddram32, LCD_DDRAM_SIZE);  // 显示内容（32 格码）
    std::memmove(s_pendingFrame.cgram, cgram8x8, sizeof(s_pendingFrame.cgram));  // 图案（8×8 点阵）
    std::memmove(s_pendingFrame.cgramUsed, effectiveUsed, sizeof(s_pendingFrame.cgramUsed));  // 并集后的名单（不是外部原样，是核实后的）
    s_pendingFrame.valid = true;   // 标记"草稿有效"，下次可以进行比对

    return updatedCells;
}

}   // namespace

// 设置 LCD 背光亮度（0-255）
void setLcdBrightness(uint8_t duty)
{
    _lcdLock();
    _setLcdBrightnessUnlocked(duty);
    _lcdUnlock();
}

// 改变当前亮度值
void changeBrightness(int delta)
{
    _lcdLock();
    _changeBrightnessUnlocked(delta);
    _lcdUnlock();
}

/*
浅睡模式下把 PWM 从"会停摆的时钟源"换到"睡着也走的时钟源"
浅睡时 APB 总线时钟（80MHz）会停
所以将背光和对比度 LEDC timer 切换为 RC_FAST 时钟源
芯片内部的 RC 振荡器（约 8MHz），浅睡期间不停
必须在 lcdInit() 之后调用。RC_FAST 在 light sleep 期间持续运行，
防止 CPU 进入 light sleep 时 APB 停摆导致 PWM 输出异常（背光闪烁）。
*/
void lcdReconfigPwmForLightSleep()
{
    _lcdLock();
    // 背光：channel 0 → timer 0
    ledc_timer_config_t blaTimer = {};  // 把结构体所有字段清空
    blaTimer.speed_mode = LEDC_LOW_SPEED_MODE;  // 低速模式
    blaTimer.duty_resolution = static_cast<ledc_timer_bit_t>(kPwmResolutionBits); // 分辨率8 位
    blaTimer.timer_num = LEDC_TIMER_0; // 选择 timer 0零号定时器
    blaTimer.freq_hz = kPwmFreq;  // 频率 5kHz（保持不变——换时钟不换输出规格）
    blaTimer.clk_cfg = LEDC_USE_RC_FAST_CLK; // RC_FAST/RTC8M 在 light sleep 期间不停摆
    esp_err_t err = ledc_timer_config(&blaTimer);  // 把这套参数写进硬件，生效
    if (err != ESP_OK) {
        LOG_LCD_ERROR("backlight timer reconfig failed: %d", static_cast<int>(err));
    }

    // 对比度：channel 2 → timer 1
    ledc_timer_config_t ctlTimer = {};  // 清空结构体所有字段
    ctlTimer.speed_mode = LEDC_LOW_SPEED_MODE;  // 低速模式
    ctlTimer.duty_resolution = static_cast<ledc_timer_bit_t>(kPwmResolutionBits); // 位分辨率
    ctlTimer.timer_num = LEDC_TIMER_1;  // 对比度用一号定时器
    ctlTimer.freq_hz = kPwmFreq;  // 5kHz不变
    ctlTimer.clk_cfg = LEDC_USE_RC_FAST_CLK;  // 换心跳
    err = ledc_timer_config(&ctlTimer);
    if (err != ESP_OK) {
        LOG_LCD_ERROR("contrast timer reconfig failed: %d", static_cast<int>(err));
    }
    _lcdUnlock();
}

// 初始化 LCD 显示模块
void lcdInit(const LcdConfig& cfg)
{
    // 创建 LCD 渲染互斥锁（造锁并且放进全局变量里）
    if (s_lcdMutex == nullptr) {s_lcdMutex = xSemaphoreCreateMutex();}

    // 引脚合法性检查
    // 快速 GPIO 路径要求数据/控制引脚位于 GPIO0~31（GPIO.out 低位寄存器直写）
    if (cfg.rs < 0 || cfg.rs > 31 || cfg.e < 0 || cfg.e > 31 ||
        cfg.d4 < 0 || cfg.d4 > 31 || cfg.d5 < 0 || cfg.d5 > 31 ||
        cfg.d6 < 0 || cfg.d6 > 31 || cfg.d7 < 0 || cfg.d7 > 31) {
        LOG_LCD_ERROR("invalid GPIO (need 0..31): rs=%d e=%d d4=%d d5=%d d6=%d d7=%d",
                      cfg.rs, cfg.e, cfg.d4, cfg.d5, cfg.d6, cfg.d7);
        return;
    }

    s_cfg = cfg;  // 保存配置到全局变量

    // 预计算快速 GPIO 掩码与半字节映射（4-bit 总线 D4..D7）
    s_maskE = 1u << s_cfg.e;   // 使能E引脚掩码
    // 数据线掩码：D4..D7 位掩码
    const uint32_t m4 = 1u << s_cfg.d4;  
    const uint32_t m5 = 1u << s_cfg.d5;
    const uint32_t m6 = 1u << s_cfg.d6;
    const uint32_t m7 = 1u << s_cfg.d7;
    s_maskData = m4 | m5 | m6 | m7;   // 数据线合并掩码
    // 查找表s_nibbleToBits：4 位值 → 对应引脚掩码，i就是第几位
    // 效果：运行时 _gpioWrite 送 4 位数据时直接查表拿掩码，零计算
    for (int i = 0; i < 16; ++i) {
        s_nibbleToBits[i] = ((i & 8) ? m7 : 0) | ((i & 4) ? m6 : 0) | ((i & 2) ? m5 : 0) | ((i & 1) ? m4 : 0);
    }

    _lcdLock();

    // 所有引脚的掩码合并：
    uint64_t pinMask = (1ULL << s_cfg.rs) | (1ULL << s_cfg.e) | (1ULL << s_cfg.d4) |
                       (1ULL << s_cfg.d5) | (1ULL << s_cfg.d6) | (1ULL << s_cfg.d7) |
                       (1ULL << s_cfg.bla) | (1ULL << s_cfg.ctl);
    gpio_config_t ioConf = {};  // 引脚配置结构体清空
    ioConf.pin_bit_mask = pinMask;    // 设置引脚
    ioConf.mode = GPIO_MODE_OUTPUT;   // 设置引脚位输出模式
    ioConf.pull_up_en = GPIO_PULLUP_DISABLE;  // 上拉电阻关掉
    ioConf.pull_down_en = GPIO_PULLDOWN_DISABLE;  // 下拉电阻关闭
    ioConf.intr_type = GPIO_INTR_DISABLE;    // 中断关闭
    gpio_config(&ioConf);   // 配置执行

    // 等待 LCD 上电稳定，避免早期指令丢失导致初始化不完整（如光标闪烁未关闭）。
    vTaskDelay(pdMS_TO_TICKS(50));

    _gpioWrite(0x33, CMD); // 强制 8-bit 初始化序列（兼容上电未知状态）
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x33, CMD); // 芯片上电状态未知（可能 8 位可能 4 位），先用 8 位模式的复位码踢它两脚
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x32, CMD); // 设置LCD切换为4位模式（数据线只用 D4~D7）
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x28, CMD); // 4-bit, 2-line, 5x8 （1602 的工作模式）
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x08, CMD); // 先关闭显示，避免初始化过程可见闪烁
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x01, CMD); // 清屏并将地址指针归位
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x06, CMD); // 设定向右写入字符，设置屏幕内容不滚动
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x0C, CMD); // 开启显示，关闭光标显示，关闭光标闪烁
    vTaskDelay(pdMS_TO_TICKS(5));

    // 保险：再次写入显示控制，确保 C/B 位被明确清零。
    _gpioWrite(0x0C, CMD);
    vTaskDelay(pdMS_TO_TICKS(2));

    _initLcdBacklightPwm(0);  // 默认亮度 0（背光 PWM 上线，亮度 0（先全暗））
    _initLcdContrastPwm(96);  // 默认对比度 96（对比度 PWM 上线，中等）

    for (int i = 0; i <= 26; i++) {
        _changeBrightnessUnlocked(10); // 渐亮背光
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    // 两帧的 ddram 全填 0x20（空格 = 空白屏）
    // cgram 全清零、cgramUsed 全 false
    // valid 全 = false（"还没渲染过"，首帧全量写）
    s_hwFrame.valid = false;
    s_pendingFrame.valid = false;
    std::memset(s_hwFrame.ddram, 0x20, LCD_DDRAM_SIZE);
    std::memset(s_pendingFrame.ddram, 0x20, LCD_DDRAM_SIZE);
    std::memset(s_hwFrame.cgram, 0, sizeof(s_hwFrame.cgram));
    std::memset(s_pendingFrame.cgram, 0, sizeof(s_pendingFrame.cgram));
    std::memset(s_hwFrame.cgramUsed, 0, sizeof(s_hwFrame.cgramUsed));
    std::memset(s_pendingFrame.cgramUsed, 0, sizeof(s_pendingFrame.cgramUsed));

    _lcdUnlock();

    LOG_LCD_INFO("LCD initialized");
}

// 显示函数(用于简单显示/调试)
void lcdText(const std::string& ltext, int line) {
    // 设置行地址
    int rowStart = 0;
    if (line == 1) rowStart = 0;
    else if (line == 2) rowStart = 16;
    else return; // 非法行号，直接返回

    _lcdLock();
    // 转换UTF-8为LCD字符编码
    std::string convertedText = stripNonAscii(ltext);

    int tsize = static_cast<int>(convertedText.size());
    for (int size = 0; size < 16; size++) { // 逐字写入待渲染缓冲
        uint8_t code = 0x20;
        if (size < tsize) {
            code = static_cast<uint8_t>(convertedText[static_cast<size_t>(size)]);
        }
        _queueCharAt(static_cast<uint8_t>(rowStart + size), code);
    }

    lcdCursor = rowStart;
    _flushPendingFrame();
    _lcdUnlock();
}

// 设置光标位置（逻辑位置，差分渲染器负责硬件光标定位）
void lcdSetCursor(int changecursor)
{
    _lcdLock();
    if (changecursor < 0) changecursor = 0;                          // 钳位下界
    if (changecursor >= LCD_DDRAM_SIZE) changecursor = LCD_DDRAM_SIZE - 1;  // 钳位上界
    lcdCursor = changecursor;
    _lcdUnlock();
}

// 重置光标到左上角
void lcdResetCursor()
{
    _lcdLock();
    lcdCursor = 0;
    _lcdUnlock();
}

// 清屏函数
void lcdClear()
{
    _lcdLock();
    std::memset(s_pendingFrame.ddram, 0x20, LCD_DDRAM_SIZE);
    std::memset(s_pendingFrame.cgram, 0, sizeof(s_pendingFrame.cgram));
    std::memset(s_pendingFrame.cgramUsed, 0, sizeof(s_pendingFrame.cgramUsed));

    _flushPendingFrame();
    lcdCursor = 0;
    currentCharSlot = 0;
    _lcdUnlock();
}

// 写入一字节的自定义字符（指定槽位填图案，不是写进硬件也不是上屏）
void lcdCreateChar(int slot, const uint8_t data[8])
{
    if (slot < 0 || slot > 7 || data == nullptr) return;
    _lcdLock();
    std::memcpy(s_pendingFrame.cgram[slot], data, 8);
    s_pendingFrame.cgramUsed[slot] = true;  // 预载即 used，与 lcdRenderDiff 显式契约一致
    _lcdUnlock();
}

// 写入一字节的自定义字符并立即显示(自动分配槽位)
// 定义图案 + 立即上屏 + 自动分配槽位
int lcdCreateCharAuto(const uint8_t data[8])
{
    if (data == nullptr) return -1;

    _lcdLock();
    int slotToUse = currentCharSlot;  // 拿当前槽位

    std::memcpy(s_pendingFrame.cgram[slotToUse], data, 8); // 图案存进草稿的槽
    _queueCharAt(static_cast<uint8_t>(lcdCursor), static_cast<uint8_t>(slotToUse));  // 在光标处标记true
    _nextCursor(); // 光标后移一格
    _flushPendingFrame();  // 上屏

    currentCharSlot = (currentCharSlot + 1) % 8;  // 槽位计数器 +1（转圈）

    if (currentCharSlot == 0) {LOG_LCD_WARN("Auto slot wrapped around, overwriting previous slots!");}
    _lcdUnlock();

    return slotToUse;
}

// 重置自动分配的槽位计数器
// 每次开始画一帧新画面之前调用
void lcdResetCharSlot()
{
    _lcdLock();
    currentCharSlot = 0;
    _lcdUnlock();
}

// 显示自定义字符
void lcdDisCustom(int index)
{
    if (index < 0 || index > 7) return; // 只能是 0~7 槽
    _lcdLock();
    _queueCharAt(static_cast<uint8_t>(lcdCursor), static_cast<uint8_t>(index));
    _nextCursor();
    _flushPendingFrame();
    _lcdUnlock();
}

// 显示普通字符
void lcdDisChar(char text)
{
    _lcdLock();
    _queueCharAt(static_cast<uint8_t>(lcdCursor), static_cast<uint8_t>(text));
    _nextCursor();
    _flushPendingFrame();
    _lcdUnlock();
}

// 连续显示整段的普通字符，不清除其他的内容，注意越界
void lcdPrint(const std::string& s)
{
    _lcdLock();
    std::string converted = stripNonAscii(s);
    for (size_t i = 0; i < converted.size(); i++) {
        _queueCharAt(static_cast<uint8_t>(lcdCursor), static_cast<uint8_t>(converted[i]));
        _nextCursor();
    }
    _flushPendingFrame();
    _lcdUnlock();
}

// 重载
void lcdPrint(const char* s) {
    if (s == nullptr) {return;}
    lcdPrint(std::string(s));
}

// 公开 API：带互斥锁的差分渲染
uint8_t lcdRenderDiff(const uint8_t ddram32[32], const uint8_t cgram8x8[8][8], const bool cgramUsed[8])
{
    _lcdLock();
    uint8_t n = _lcdRenderDiffUnlocked(ddram32, cgram8x8, cgramUsed);
    _lcdUnlock();
    return n;
}

// 盖布前拍照存档
// 把当前画面和光标位置备份起来，为覆盖显示（进度条等）做准备
void lcdPushOverlayFrame()
{
    _lcdLock();
    // 整个草稿帧（ddram + cgram + 标记）拷进备份
    if (s_overlayBackupValid) {
        LOG_LCD_WARN("lcdPushOverlayFrame: overlay already active, skip nested push");
        return;  // 防止嵌套 push 覆盖已有备份
    }
    std::memcpy(&s_overlayBackupFrame, &s_pendingFrame, sizeof(LcdFrameState));
    s_overlayBackupCursor = lcdCursor;  // 	光标位置也存档
    s_overlayBackupValid = true;   // 盖章"有货"
    _lcdUnlock();
}

// 恢复存档的画面
void lcdPopOverlayFrame()
{
    _lcdLock();
    // 没有“盖章”说明没存过档或者数据是垃圾数据 -> 直接走人
    if (!s_overlayBackupValid) {
        _lcdUnlock();
        return;
    }
    // 用差分渲染把备份内容画回屏幕（不是硬刷全屏——进度条和菜单重叠的部分只改差异，高效）
    _lcdRenderDiffUnlocked(s_overlayBackupFrame.ddram, s_overlayBackupFrame.cgram, s_overlayBackupFrame.cgramUsed);
    lcdCursor = s_overlayBackupCursor;   // 光标归位
    std::memcpy(&s_pendingFrame, &s_overlayBackupFrame, sizeof(LcdFrameState)); // 草稿也同步成备份内容（保证下帧差分基准一致）
    s_overlayBackupValid = false;  // 用完作废，防止二次 pop
    _lcdUnlock();
}