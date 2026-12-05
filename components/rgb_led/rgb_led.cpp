#include "rgb_led.h"

#include "logger.h"

#include "driver/rmt_tx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace {

/*
SK6812 灯珠的"密码本"——单总线上 0 和 1 的脉冲时序规格
SK6812 的数据线上没有时钟线，全靠脉冲宽度编码信息
高电平的长短决定是 0 还是 1——0 的高电平短（300ns），1 的高电平长（600ns）
*/
constexpr uint32_t kResolutionHz = 10 * 1000 * 1000; // 10MHz 分辨率 → 1 tick = 100ns（WS2812/SK6812 时序）
constexpr uint16_t kT0H = 3;   // 300ns，0 码的高电平时长
constexpr uint16_t kT0L = 9;   // 900ns，0 码的低电平时长
constexpr uint16_t kT1H = 6;   // 600ns，1 码的高电平时长
constexpr uint16_t kT1L = 6;   // 600ns，1 码的低电平时长
constexpr uint16_t kResetTicks = 1000; // 100µs 低电平复位（复位码：超过 50µs 的低电平，灯珠认为"这帧结束了"）

/*SK6812 的单总线协议全靠脉冲宽度编码（0 码 300ns、1 码 600ns）——和红外遥控的"用脉宽传数据"是同一个需求。RMT 硬件能按纳秒级精度输出脉冲序列，CPU 只管把数据交给它，时序它自己搞定。*/
rmt_channel_handle_t s_txChan = nullptr; // RMT发送通道句柄（所有发送都通过它）
rmt_encoder_handle_t s_copyEncoder = nullptr;  // RMT 编码器句柄（把数据"原样照抄"成 RMT 波形的翻译器）
SemaphoreHandle_t s_mutex = nullptr;  // 锁
RgbColor s_color{0, 0, 0};   // 存放当前颜色的结构体
uint8_t s_brightness = 128;  // 当前亮度，默认128半亮
bool s_ready = false;  // 就绪标志（初始化变为true）

// 发送颜色和亮度给灯珠的函数（核心）
void sendFrame(RgbColor color, uint8_t brightness)
{
    if (!s_ready) return;  // 初始化没准备好直接返回
    // 每个颜色分量按亮度打折：亮度 128（半亮）时，255 的绿变成 128 的绿
    const uint8_t g = (uint8_t)((color.g * (uint16_t)brightness) / 255);
    const uint8_t r = (uint8_t)((color.r * (uint16_t)brightness) / 255);
    const uint8_t b = (uint8_t)((color.b * (uint16_t)brightness) / 255);
    const uint8_t grb[3] = {g, r, b};  // GRB 换序（SK6812 的怪癖）

    rmt_symbol_word_t symbols[25]; // 脉冲符号数组（存"这帧要发的 25 个脉冲波形"）
    int n = 0;   //填表计数器
    // 逐位编码成脉冲（核心循环）
    for (uint8_t byte : grb) {  // 从数组中取出每个字节
        for (int bit = 7; bit >= 0; --bit) {  // 一个字节从最高位开始
            const bool one = (byte >> bit) & 0x01;  // 取出当前最高位
            // 填一个脉冲符号——把当前位编成 0 码或 1 码的波形
            symbols[n].level0 = 1;  // 第一段：高电平
            symbols[n].duration0 = one ? kT1H : kT0H;  // 高电平持续多久——1 码 600ns / 0 码 300ns（是1就是kT1H，0就是kT0H）
            symbols[n].level1 = 0;  // 第二段：低电平
            symbols[n].duration1 = one ? kT1L : kT0L;  // 低电平持续多久——1 码 600ns / 0 码 900ns
            ++n;  // 填完一格，自增1
        }
    }
    // 复位符号，24 个数据位编码完后，补一格"帧结束标记"
    symbols[n].level0 = 0;   // 低电平开始
    symbols[n].duration0 = kResetTicks;  // 低电平保持 100µs
    symbols[n].level1 = 0;  // 第二段也是低
    symbols[n].duration1 = 1;   // 占 1 tick（凑格式用）
    ++n;  // 填完第25格

    rmt_transmit_config_t txCfg = {};   // 发送的配置结构体（全默认，不用调）
    // 启动发送
    if (rmt_transmit(s_txChan, s_copyEncoder, symbols, sizeof(symbols[0]) * n, &txCfg) != ESP_OK) {LOG_RGB_ERROR("RMT transmit failed");}
    rmt_tx_wait_all_done(s_txChan, 100);  // 等硬件发完（100ms 超时保护）
}

// 上锁sendFrame
void applyState()
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    sendFrame(s_color, s_brightness);
    xSemaphoreGive(s_mutex);
}

} // namespace

// 初始化函数
void rgbLedInit()
{
    if (s_ready) {return;}  // 重复初始化不重建 mutex/RMT 通道
    s_mutex = xSemaphoreCreateMutex();  // 造锁
    // 配 RMT 发送通道（引脚 + 时序）
    rmt_tx_channel_config_t chanCfg = {};
    chanCfg.gpio_num = (gpio_num_t)RGB_LED_GPIO;  // 48引脚
    chanCfg.clk_src = RMT_CLK_SRC_DEFAULT;   // 时钟源自动
    chanCfg.resolution_hz = kResolutionHz;   // 1 tick = 100ns（SK6812 时序精度）
    chanCfg.mem_block_symbols = 64;  //硬件缓冲区能存64个脉冲符号（但是本项目只用25个）
    chanCfg.trans_queue_depth = 4;   // 发送队列的深度
    if (rmt_new_tx_channel(&chanCfg, &s_txChan) != ESP_OK) {
        LOG_RGB_ERROR("RMT TX channel create failed on GPIO%d", RGB_LED_GPIO);
        vSemaphoreDelete(s_mutex);  // 创建通道失败要清锁
        s_mutex = nullptr;
        return;
    }
    // 造编码器 + 使能通道
    rmt_copy_encoder_config_t encCfg = {};
    if (rmt_new_copy_encoder(&encCfg, &s_copyEncoder) != ESP_OK) {
        LOG_RGB_ERROR("RMT copy encoder create failed");
        rmt_del_channel(s_txChan);  // 回滚已创建的通道
        vSemaphoreDelete(s_mutex);
        s_mutex = nullptr;
        return;
    }
    if (rmt_enable(s_txChan) != ESP_OK) {
        LOG_RGB_ERROR("RMT enable failed");
        rmt_del_encoder(s_copyEncoder);  // 回滚编码器
        rmt_del_channel(s_txChan);       // 回滚通道
        vSemaphoreDelete(s_mutex);
        s_mutex = nullptr;
        return;
    }

    s_ready = true;   // 初始化完成标志
    s_color = RgbColors::Blue;  // 刚开始蓝灯
    s_brightness = 128;  // 初始半亮
    applyState();    // 上锁+发送→灯珠点亮
    LOG_RGB_INFO("RGB LED initialized on GPIO%d", RGB_LED_GPIO);
}

// 设置颜色函数
void rgbLedSetColor(RgbColor color)
{
    if (!s_ready || s_mutex == nullptr) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);  // 上锁
    const bool changed = (color != s_color);  // 标志颜色是否改变
    s_color = color;  // 保存到全局变量，记录当前颜色
    if (changed) sendFrame(s_color, s_brightness);  // 颜色真改变了才设置（亮度不变）
    xSemaphoreGive(s_mutex);  // 解锁
}

// 设置设定的rgb颜色
void rgbLedSetColor(uint8_t r, uint8_t g, uint8_t b){rgbLedSetColor(RgbColor{r, g, b});}

// 设置亮度
void rgbLedSetBrightness(uint8_t brightness)
{
    if (!s_ready || s_mutex == nullptr) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);  // 上锁
    const bool changed = (brightness != s_brightness); // 标记亮度是否改变
    s_brightness = brightness;  // 保存亮度到全局变量
    if (changed) sendFrame(s_color, s_brightness); // 亮度改变才上色
    xSemaphoreGive(s_mutex); // 解锁
}