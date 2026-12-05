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

int brightness = 0; // 默认亮度

namespace {

// LCD 显示命令模式（仅内部使用）
constexpr uint8_t CMD = 0; ///< 表示发送的是 LCD 命令
constexpr uint8_t CHR = 1; ///< 表示发送的是 LCD 字符数据

int lcdCursor = 0; // 当前光标位置，0~31

int s_contrast = 128; // 默认对比度（仅内部使用）

// LCD 渲染互斥锁：防止 scanButtonsTask / _menuTask / loopTask 并发写 GPIO
SemaphoreHandle_t s_lcdMutex = nullptr;

void _lcdLock()   { if (s_lcdMutex) xSemaphoreTake(s_lcdMutex, portMAX_DELAY); }
void _lcdUnlock() { if (s_lcdMutex) xSemaphoreGive(s_lcdMutex); }

// 引脚配置与快速 GPIO 预计算掩码（lcdInit 时填充）
LcdConfig s_cfg;
uint32_t s_maskE = 0;        // E 引脚位掩码
uint32_t s_maskData = 0;     // D4~D7 合并掩码
uint32_t s_nibbleToBits[16]; // 4-bit 半字节值 -> GPIO.out 位映射

// 自定义字符槽位自动管理
int currentCharSlot = 0; // 当前自动分配的槽位 (0~7)

// ==============================
// CGRAM 差分写入统计（用于效率分析）
// ==============================
// diff 策略：仅当槽位内容变化时写入
// 全量策略基线：每帧所有被使用的槽位都无条件写入
uint32_t s_cgramDiffWrites = 0;   // 实际触发的 CGRAM 写入次数（差分）
uint32_t s_cgramFullBaseline = 0; // 全量重写基线：每帧每个有效槽累加
uint32_t s_cgramFrameCount = 0;   // 调用 lcdRenderDiff 的总帧数

constexpr uint8_t LCD_DDRAM_SIZE = 32;
constexpr uint8_t LCD_CGRAM_SLOTS = 8;
constexpr uint8_t LCD_CGRAM_ROWS = 8;

// PWM 参数（5kHz / 8-bit）
constexpr uint32_t kPwmFreq = 5000;
constexpr uint32_t kPwmResolutionBits = 8;
constexpr uint32_t kPwmMaxDuty = (1u << kPwmResolutionBits) - 1;

// ==============================
// 差分刷新缓存
// ==============================
struct LcdFrameState {
    bool valid;
    uint8_t ddram[LCD_DDRAM_SIZE];
    uint8_t cgram[LCD_CGRAM_SLOTS][LCD_CGRAM_ROWS];
    bool cgramUsed[LCD_CGRAM_SLOTS];
};

// 当前硬件状态（上次成功渲染的状态）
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

// 待渲染的目标状态（由上层调用 lcdRenderDiff 更新）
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
int s_overlayBackupCursor = 0;
bool s_overlayBackupValid = false;

void _gpioWrite(int data, int mode); // 前置声明
uint8_t _lcdRenderDiffUnlocked(const uint8_t ddram32[32], const uint8_t cgram8x8[8][8], const bool cgramUsed[8]);

void _writeCgramSlot(uint8_t slot, const uint8_t data[LCD_CGRAM_ROWS]) {
    if (slot >= LCD_CGRAM_SLOTS || data == nullptr) return;

    int cgramAddr = 0x40 | (slot << 3);
    _gpioWrite(cgramAddr, CMD);
    for (uint8_t i = 0; i < LCD_CGRAM_ROWS; ++i) {
        _gpioWrite(data[i], CHR);
    }
}

bool _isCustomCode(uint8_t code) {
    return code <= 7;
}

void _setHardwareCursor(uint8_t pos) {
    if (pos >= LCD_DDRAM_SIZE) return;

    const uint8_t col = pos % 16;
    const uint8_t rowBase = (pos < 16) ? 0x00 : 0x40;
    _gpioWrite(0x80 | (rowBase + col), CMD);
}

void _writeCharAt(uint8_t pos, uint8_t code) {
    if (pos >= 32) return;
    _setHardwareCursor(pos);
    _gpioWrite(static_cast<int>(code), CHR);
}

void _queueCharAt(uint8_t pos, uint8_t code) {
    if (pos >= LCD_DDRAM_SIZE) return;
    s_pendingFrame.ddram[pos] = code;
}

void _rebuildPendingCgramUsageFromDdram() {
    // 只做并集：保留 lcdCreateChar 预载的 used 标记（显式预载即视为 used），
    // 再并入 DDARM 实际引用的槽位（不可先清零，否则预载槽会漏写进硬件）。
    for (uint8_t pos = 0; pos < LCD_DDRAM_SIZE; ++pos) {
        const uint8_t code = s_pendingFrame.ddram[pos];
        if (_isCustomCode(code)) {
            s_pendingFrame.cgramUsed[code] = true;
        }
    }
}

uint8_t _flushPendingFrame() {
    _rebuildPendingCgramUsageFromDdram();
    return _lcdRenderDiffUnlocked(s_pendingFrame.ddram, s_pendingFrame.cgram, s_pendingFrame.cgramUsed);
}

// 触发E引脚（快速寄存器直写保持时序）
void _triggerE() {
    esp_rom_delay_us(3);
    GPIO.out_w1ts = s_maskE;
    esp_rom_delay_us(3);
    GPIO.out_w1tc = s_maskE;
    esp_rom_delay_us(3);
}

// 写入一个数据或指令（4-bit GPIO 直写）
void _gpioWrite(int data, int mode) {
    // 设定模式(指令/字符)
    gpio_set_level(static_cast<gpio_num_t>(s_cfg.rs), mode);

    // 前四位
    GPIO.out = (GPIO.out & ~s_maskData) | s_nibbleToBits[(data >> 4) & 0x0F];
    _triggerE();

    // 后四位
    GPIO.out = (GPIO.out & ~s_maskData) | s_nibbleToBits[data & 0x0F];
    _triggerE();

    // HD44780 指令执行时间：普通指令/数据写入约 37us，清屏/归位需约 1.52ms。
    if (mode == CMD && (data == 0x01 || data == 0x02)) {
        esp_rom_delay_us(1600);
    } else {
        esp_rom_delay_us(40);
    }
}

void _setLcdBrightnessUnlocked(uint8_t duty) {
    if (duty > kPwmMaxDuty) duty = kPwmMaxDuty;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    if (brightness != duty) {
        brightness = duty;
    }
}

void _changeBrightnessUnlocked(int delta) {
    brightness += delta;
    if (brightness < 0) brightness = 0;
    if (brightness > 255) brightness = 255;
    _setLcdBrightnessUnlocked(static_cast<uint8_t>(brightness));
}

// 初始化 LCD 对比度 PWM（LEDC）
void _initLcdContrastPwm(uint8_t initialDuty = 128) {
    ledc_timer_config_t timerCfg = {};
    timerCfg.speed_mode = LEDC_LOW_SPEED_MODE;
    timerCfg.duty_resolution = static_cast<ledc_timer_bit_t>(kPwmResolutionBits);
    timerCfg.timer_num = LEDC_TIMER_1;
    timerCfg.freq_hz = kPwmFreq;
    timerCfg.clk_cfg = LEDC_AUTO_CLK;
    esp_err_t err = ledc_timer_config(&timerCfg);
    if (err != ESP_OK) {
        LOG_LCD_ERROR("contrast timer config failed: %d", static_cast<int>(err));
    }

    ledc_channel_config_t chCfg = {};
    chCfg.gpio_num = s_cfg.ctl;
    chCfg.speed_mode = LEDC_LOW_SPEED_MODE;
    chCfg.channel = LEDC_CHANNEL_2;
    chCfg.timer_sel = LEDC_TIMER_1;
    chCfg.duty = initialDuty;
    chCfg.hpoint = 0;
    chCfg.sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE; // light sleep 期间保持 PWM 输出
    err = ledc_channel_config(&chCfg);
    if (err != ESP_OK) {
        LOG_LCD_ERROR("contrast channel config failed: %d", static_cast<int>(err));
    }
    s_contrast = initialDuty;
}

// 初始化 LCD 背光 PWM（LEDC）
void _initLcdBacklightPwm(uint8_t initialDuty = 255) {
    ledc_timer_config_t timerCfg = {};
    timerCfg.speed_mode = LEDC_LOW_SPEED_MODE;
    timerCfg.duty_resolution = static_cast<ledc_timer_bit_t>(kPwmResolutionBits);
    timerCfg.timer_num = LEDC_TIMER_0;
    timerCfg.freq_hz = kPwmFreq;
    timerCfg.clk_cfg = LEDC_AUTO_CLK;
    esp_err_t err = ledc_timer_config(&timerCfg);
    if (err != ESP_OK) {
        LOG_LCD_ERROR("backlight timer config failed: %d", static_cast<int>(err));
    }

    ledc_channel_config_t chCfg = {};
    chCfg.gpio_num = s_cfg.bla;
    chCfg.speed_mode = LEDC_LOW_SPEED_MODE;
    chCfg.channel = LEDC_CHANNEL_0;
    chCfg.timer_sel = LEDC_TIMER_0;
    chCfg.duty = initialDuty;
    chCfg.hpoint = 0;
    chCfg.sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE; // light sleep 期间保持 PWM 输出
    err = ledc_channel_config(&chCfg);
    if (err != ESP_OK) {
        LOG_LCD_ERROR("backlight channel config failed: %d", static_cast<int>(err));
    }
}

// 光标向后移动一格
void _nextCursor() {
    if (lcdCursor >= LCD_DDRAM_SIZE) {
        LOG_LCD_WARN("LCD cursor out of bounds: %d", lcdCursor);
        lcdCursor = LCD_DDRAM_SIZE; // 将光标设置为显示区域外
        return;
    }
    lcdCursor += 1;
}

// Replace non-ASCII UTF-8 with spaces
std::string convertUtf8ToAscii(const std::string& text) {
    std::string result;
    result.reserve(text.length());
    size_t i = 0;
    while (i < text.length()) {
        if (static_cast<uint8_t>(text[i]) >= 0x80) {
            // 跳过 UTF-8 多字节序列，替换为空格
            if (static_cast<uint8_t>(text[i]) >= 0xF0) i += 4;
            else if (static_cast<uint8_t>(text[i]) >= 0xE0) i += 3;
            else if (static_cast<uint8_t>(text[i]) >= 0xC0) i += 2;
            else i += 1;
            result += ' ';
        } else {
            result += text[i];
            i++;
        }
    }
    return result;
}

// 未加锁版本的差分渲染（内部使用）
uint8_t _lcdRenderDiffUnlocked(const uint8_t ddram32[32], const uint8_t cgram8x8[8][8], const bool cgramUsed[8]) {
    uint8_t updatedCells = 0;
    bool slotChanged[8] = {false};
    bool effectiveUsed[8] = {false};

    // 统一“槽位是否被使用”的判断：外部传入标记 + DDRAM 中实际引用。
    for (uint8_t pos = 0; pos < LCD_DDRAM_SIZE; ++pos) {
        const uint8_t code = ddram32[pos];
        if (_isCustomCode(code)) {
            effectiveUsed[code] = true;
        }
    }
    if (cgramUsed != nullptr) {
        for (uint8_t slot = 0; slot < LCD_CGRAM_SLOTS; ++slot) {
            effectiveUsed[slot] = effectiveUsed[slot] || cgramUsed[slot];
        }
    }

    // 先更新本帧用到的 CGRAM 槽位（仅当点阵变化时才写）
    ++s_cgramFrameCount;
    for (int slot = 0; slot < 8; slot++) {
        if (!effectiveUsed[slot]) continue;

        ++s_cgramFullBaseline; // 全量策略基线：每个有效槽都会写

        const bool needWrite = (!s_hwFrame.valid)
            || (!s_hwFrame.cgramUsed[slot])
            || (std::memcmp(s_hwFrame.cgram[slot], cgram8x8[slot], 8) != 0);
        if (needWrite) {
            _writeCgramSlot(slot, cgram8x8[slot]);
            std::memcpy(s_hwFrame.cgram[slot], cgram8x8[slot], 8);
            slotChanged[slot] = true;
            ++s_cgramDiffWrites; // 差分策略：仅内容实际变化时计数
        }
        s_hwFrame.cgramUsed[slot] = true;
    }

    // DDRAM 差分写入：字符码变化 or 该位置引用的自定义槽位刚被重写
    for (uint8_t pos = 0; pos < LCD_DDRAM_SIZE; pos++) {
        const uint8_t code = ddram32[pos];
        const bool changed = (!s_hwFrame.valid) || (s_hwFrame.ddram[pos] != code);
        const bool affectedBySlot = _isCustomCode(code) && slotChanged[code];
        if (changed || affectedBySlot) {
            _writeCharAt(pos, code);
            s_hwFrame.ddram[pos] = code;
            if (updatedCells < 255) updatedCells++;
        }
    }

    // 更新 lastCgramUsed：未使用的槽位标记为 false（下帧若再次使用可正确触发写入）
    for (int slot = 0; slot < 8; slot++) {
        if (!effectiveUsed[slot]) {
            s_hwFrame.cgramUsed[slot] = false;
        }
    }

    s_hwFrame.valid = true;

    // 同步待渲染缓冲，保证统一差分路径与直接差分路径一致。
    // memmove：_flushPendingFrame 路径下源与目标是同一块内存（自拷贝）
    std::memmove(s_pendingFrame.ddram, ddram32, LCD_DDRAM_SIZE);
    std::memmove(s_pendingFrame.cgram, cgram8x8, sizeof(s_pendingFrame.cgram));
    std::memmove(s_pendingFrame.cgramUsed, effectiveUsed, sizeof(s_pendingFrame.cgramUsed));
    s_pendingFrame.valid = true;

    return updatedCells;
}

bool lcdValidateConfig(const LcdConfig& cfg) {
    // 快速 GPIO 路径要求数据/控制引脚位于 GPIO0~31（GPIO.out 低位寄存器直写）
    if (cfg.rs < 0 || cfg.rs > 31 || cfg.e < 0 || cfg.e > 31 ||
        cfg.d4 < 0 || cfg.d4 > 31 || cfg.d5 < 0 || cfg.d5 > 31 ||
        cfg.d6 < 0 || cfg.d6 > 31 || cfg.d7 < 0 || cfg.d7 > 31) {
        LOG_LCD_ERROR("invalid GPIO (need 0..31): rs=%d e=%d d4=%d d5=%d d6=%d d7=%d",
                      cfg.rs, cfg.e, cfg.d4, cfg.d5, cfg.d6, cfg.d7);
        return false;
    }
    return true;
}

void lcdPrecomputeGpioMasks() {
    // 预计算快速 GPIO 掩码与半字节映射（4-bit 总线 D4..D7）
    s_maskE = 1u << s_cfg.e;
    const uint32_t m4 = 1u << s_cfg.d4;
    const uint32_t m5 = 1u << s_cfg.d5;
    const uint32_t m6 = 1u << s_cfg.d6;
    const uint32_t m7 = 1u << s_cfg.d7;
    s_maskData = m4 | m5 | m6 | m7;
    for (int i = 0; i < 16; ++i) {
        s_nibbleToBits[i] = ((i & 8) ? m7 : 0) | ((i & 4) ? m6 : 0) | ((i & 2) ? m5 : 0) | ((i & 1) ? m4 : 0);
    }
}

void lcdConfigureGpioAndPowerUp() {
    _lcdLock();

    uint64_t pinMask = (1ULL << s_cfg.rs) | (1ULL << s_cfg.e) | (1ULL << s_cfg.d4) |
                       (1ULL << s_cfg.d5) | (1ULL << s_cfg.d6) | (1ULL << s_cfg.d7) |
                       (1ULL << s_cfg.bla) | (1ULL << s_cfg.ctl);
    gpio_config_t ioConf = {};
    ioConf.pin_bit_mask = pinMask;
    ioConf.mode = GPIO_MODE_OUTPUT;
    ioConf.pull_up_en = GPIO_PULLUP_DISABLE;
    ioConf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    ioConf.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&ioConf);

    // 等待 LCD 上电稳定，避免早期指令丢失导致初始化不完整（如光标闪烁未关闭）。
    vTaskDelay(pdMS_TO_TICKS(50));
}

void lcdSendHd44780InitSequence() {
    _gpioWrite(0x33, CMD); // 强制 8-bit 初始化序列（兼容上电未知状态）
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x33, CMD);
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x32, CMD); // 设置LCD切换为4位模式
    vTaskDelay(pdMS_TO_TICKS(5));
    _gpioWrite(0x28, CMD); // 4-bit, 2-line, 5x8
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
}

void lcdInitPwmAndFrameBuffers() {
    _initLcdBacklightPwm(0);  // 默认亮度 0
    _initLcdContrastPwm(96);  // 默认对比度 96

    for (int i = 0; i <= 26; i++) {
        _changeBrightnessUnlocked(10); // 渐亮背光
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    s_hwFrame.valid = false;
    s_pendingFrame.valid = false;
    std::memset(s_hwFrame.ddram, 0x20, LCD_DDRAM_SIZE);
    std::memset(s_pendingFrame.ddram, 0x20, LCD_DDRAM_SIZE);
    std::memset(s_hwFrame.cgram, 0, sizeof(s_hwFrame.cgram));
    std::memset(s_pendingFrame.cgram, 0, sizeof(s_pendingFrame.cgram));
    std::memset(s_hwFrame.cgramUsed, 0, sizeof(s_hwFrame.cgramUsed));
    std::memset(s_pendingFrame.cgramUsed, 0, sizeof(s_pendingFrame.cgramUsed));
}

} // namespace

// 设置 LCD 背光亮度（0-255）
void setLcdBrightness(uint8_t duty) {
    _lcdLock();
    _setLcdBrightnessUnlocked(duty);
    _lcdUnlock();
}

// 改变当前亮度值
void changeBrightness(int delta) {
    _lcdLock();
    _changeBrightnessUnlocked(delta);
    _lcdUnlock();
}

/**
 * @brief 将背光和对比度 LEDC timer 切换为 RC_FAST 时钟源
 * @details 必须在 lcdInit() 之后调用。RC_FAST 在 light sleep 期间持续运行，
 *          防止 CPU 进入 light sleep 时 APB 停摆导致 PWM 输出异常（背光闪烁）。
 */
void lcdReconfigPwmForLightSleep() {
    _lcdLock();
    // 背光：channel 0 → timer 0
    ledc_timer_config_t blaTimer = {};
    blaTimer.speed_mode = LEDC_LOW_SPEED_MODE;
    blaTimer.duty_resolution = static_cast<ledc_timer_bit_t>(kPwmResolutionBits);
    blaTimer.timer_num = LEDC_TIMER_0;
    blaTimer.freq_hz = kPwmFreq;
    blaTimer.clk_cfg = LEDC_USE_RC_FAST_CLK; // RC_FAST/RTC8M 在 light sleep 期间不停摆
    esp_err_t err = ledc_timer_config(&blaTimer);
    if (err != ESP_OK) {
        LOG_LCD_ERROR("backlight timer reconfig failed: %d", static_cast<int>(err));
    }

    // 对比度：channel 2 → timer 1
    ledc_timer_config_t ctlTimer = {};
    ctlTimer.speed_mode = LEDC_LOW_SPEED_MODE;
    ctlTimer.duty_resolution = static_cast<ledc_timer_bit_t>(kPwmResolutionBits);
    ctlTimer.timer_num = LEDC_TIMER_1;
    ctlTimer.freq_hz = kPwmFreq;
    ctlTimer.clk_cfg = LEDC_USE_RC_FAST_CLK;
    err = ledc_timer_config(&ctlTimer);
    if (err != ESP_OK) {
        LOG_LCD_ERROR("contrast timer reconfig failed: %d", static_cast<int>(err));
    }
    _lcdUnlock();
}

// 初始化 LCD 显示模块
void lcdInit(const LcdConfig& cfg) {
    // 创建 LCD 渲染互斥锁
    if (s_lcdMutex == nullptr) {
        s_lcdMutex = xSemaphoreCreateMutex();
    }

    if (!lcdValidateConfig(cfg)) {
        return;
    }

    s_cfg = cfg;

    lcdPrecomputeGpioMasks();

    lcdConfigureGpioAndPowerUp();

    lcdSendHd44780InitSequence();

    lcdInitPwmAndFrameBuffers();

    _lcdUnlock();

    LOG_LCD_INFO("LCD initialized");
}

// 显示函数(用于简单显示/调试)
void lcdText(const std::string& ltext, int line) {
    // 设置行地址
    int rowStart = 0;
    if (line == 1)
        rowStart = 0;
    else if (line == 2)
        rowStart = 16;
    else
        return; // 非法行号，直接返回

    _lcdLock();
    // 转换UTF-8为LCD字符编码
    std::string convertedText = convertUtf8ToAscii(ltext);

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
void lcdSetCursor(int changecursor) {
    _lcdLock();
    lcdCursor = changecursor;
    _lcdUnlock();
}

void lcdResetCursor() {
    _lcdLock();
    lcdCursor = 0;
    _lcdUnlock();
}

// 清除LCD屏幕内容
void lcdClear() {
    _lcdLock();
    std::memset(s_pendingFrame.ddram, 0x20, LCD_DDRAM_SIZE);
    std::memset(s_pendingFrame.cgram, 0, sizeof(s_pendingFrame.cgram));
    std::memset(s_pendingFrame.cgramUsed, 0, sizeof(s_pendingFrame.cgramUsed));

    _flushPendingFrame();
    lcdCursor = 0;
    currentCharSlot = 0;
    _lcdUnlock();
}

// 写入一字节的自定义字符（手动指定槽位）
void lcdCreateChar(int slot, const uint8_t data[8]) {
    if (slot < 0 || slot > 7 || data == nullptr) return;
    _lcdLock();
    std::memcpy(s_pendingFrame.cgram[slot], data, 8);
    s_pendingFrame.cgramUsed[slot] = true;  // 预载即 used，与 lcdRenderDiff 显式契约一致
    _lcdUnlock();
}

// 写入一字节的自定义字符并立即显示(自动分配槽位)
int lcdCreateCharAuto(const uint8_t data[8]) {
    if (data == nullptr) return -1;

    _lcdLock();
    int slotToUse = currentCharSlot;

    std::memcpy(s_pendingFrame.cgram[slotToUse], data, 8);
    _queueCharAt(static_cast<uint8_t>(lcdCursor), static_cast<uint8_t>(slotToUse));
    _nextCursor();
    _flushPendingFrame();

    currentCharSlot = (currentCharSlot + 1) % 8;

    if (currentCharSlot == 0) {
        LOG_LCD_WARN("Auto slot wrapped around, overwriting previous slots!");
    }
    _lcdUnlock();

    return slotToUse;
}

// 重置自动分配的槽位计数器
void lcdResetCharSlot() {
    _lcdLock();
    currentCharSlot = 0;
    _lcdUnlock();
}

// 显示自定义字符
void lcdDisCustom(int index) {
    if (index < 0 || index > 7) return; // 只能是 0~7 槽
    _lcdLock();
    _queueCharAt(static_cast<uint8_t>(lcdCursor), static_cast<uint8_t>(index));
    _nextCursor();
    _flushPendingFrame();
    _lcdUnlock();
}

// 显示普通字符
void lcdDisChar(char text) {
    _lcdLock();
    _queueCharAt(static_cast<uint8_t>(lcdCursor), static_cast<uint8_t>(text));
    _nextCursor();
    _flushPendingFrame();
    _lcdUnlock();
}

// 连续显示整段的普通字符，不清除其他的内容，注意越界
void lcdPrint(const std::string& s) {
    _lcdLock();
    std::string converted = convertUtf8ToAscii(s);
    for (size_t i = 0; i < converted.size(); i++) {
        _queueCharAt(static_cast<uint8_t>(lcdCursor), static_cast<uint8_t>(converted[i]));
        _nextCursor();
    }
    _flushPendingFrame();
    _lcdUnlock();
}

void lcdPrint(const char* s) {
    if (s == nullptr) {
        return;
    }
    lcdPrint(std::string(s));
}

// 公开 API：带互斥锁的差分渲染
uint8_t lcdRenderDiff(const uint8_t ddram32[32], const uint8_t cgram8x8[8][8], const bool cgramUsed[8]) {
    _lcdLock();
    uint8_t n = _lcdRenderDiffUnlocked(ddram32, cgram8x8, cgramUsed);
    _lcdUnlock();
    return n;
}

void lcdPushOverlayFrame() {
    _lcdLock();
    std::memcpy(&s_overlayBackupFrame, &s_pendingFrame, sizeof(LcdFrameState));
    s_overlayBackupCursor = lcdCursor;
    s_overlayBackupValid = true;
    _lcdUnlock();
}

void lcdPopOverlayFrame() {
    _lcdLock();
    if (!s_overlayBackupValid) {
        _lcdUnlock();
        return;
    }
    _lcdRenderDiffUnlocked(s_overlayBackupFrame.ddram, s_overlayBackupFrame.cgram, s_overlayBackupFrame.cgramUsed);
    lcdCursor = s_overlayBackupCursor;
    std::memcpy(&s_pendingFrame, &s_overlayBackupFrame, sizeof(LcdFrameState));
    s_overlayBackupValid = false;
    _lcdUnlock();
}
