#include "protocol.h"

#include <atomic>

#include "esp_task_wdt.h"

#include "logger.h"

// 回调与开关可能由不同任务读写（组装根写、推流泵读）
namespace {

std::atomic<FrameSink> s_frameSink{nullptr}; // 存放渲染回调函数的指针
std::atomic<bool> s_enabled{true}; // 存放推流开关的状态

} // namespace

// 把渲染回调函数存进全局变量s_frameSink（之后解析完一帧就自动调用）
// 回调函数会调用 lcdRenderDiff 等函数，写入 LCD 屏幕状态
void protocolSetFrameSink(FrameSink sink) {s_frameSink.store(sink);}

// 设置开关
void protocolSetEnabled(bool enabled) {s_enabled.store(enabled);}

// 解析帧函数
bool protocolParse(const uint8_t* raw, size_t fullLen, DisplayFrame& out)
{
    // 构建 32 字节帧缓冲（DDRAM） + 8 槽自定义字符（CGRAM）
    for (int k = 0; k < 32; k++) out.ddram[k] = ' ';  // DDRAM全填空格
    for (int s = 0; s < 8; s++) {
        for (int b = 0; b < 8; b++) out.cgram[s][b] = 0;  // CGRAM全清零
        out.cgramUsed[s] = false;  // CGRAM标记未使用
    }

    if (fullLen < 6) {  // 头(2) + 长度(1) + 帧率(2) + 最少1字节数据
        LOG_DISPLAY_WARN("数据包太短，无法解析");
        return false;
    }

    // 检查协议头
    if (raw[0] != 0xAA || raw[1] != 0x55) {
        LOG_DISPLAY_WARN("无效数据头");
        return false;
    }
    // 经过帧头之后：
    // 内嵌长度字节校验：调用方若传入多帧拼接缓冲，以 raw[2] 为解析上界防越界
    size_t end = fullLen;
    // raw[2]是这个帧自己声明的长度字节（用帧自己声明的长度当围栏，只解析本帧的范围，不啃到下一帧的数据）
    if (raw[2] >= 6 && raw[2] < fullLen) { // 内嵌长度在缓冲区大小之内
        end = raw[2];  // 设置解析结束位置为内嵌长度字节
        LOG_DISPLAY_WARN("内嵌长度 %u < 缓冲长度 %u，按内嵌长度解析",(unsigned)raw[2], (unsigned)fullLen);
    }

    unsigned int i = 5;   // 从数据体开始（前 5 个是帧头/长度/帧率）
    uint8_t customCharIndex = 0; // 自定义字符编号（0~7）
    uint8_t cursor = 0;          // 帧缓冲光标 0~31

    // 安全计数器，防止无限循环
    unsigned int loopCounter = 0;
    const unsigned int maxLoops = 1000; // 最大循环次数限制

    while (i < end && cursor < 32 && loopCounter < maxLoops) {
        loopCounter++;

        // 每处理10个字符就喂一次狗
        if (loopCounter % 10 == 0) {esp_task_wdt_reset();}
        uint8_t flag = raw[i++];
        // 开头是0x00说明后面是一个 ASCII 字符
        if (flag == 0x00) {
            if (i >= end) break;  // i已到边界结束退出循环
            uint8_t c0 = raw[i++];  // flag后一个字节是 ASCII 字符

            // ASCII 直接写入帧缓冲
            if (c0 < 0x80) {out.ddram[cursor++] = c0;}
            // UTF-8 多字节序列（含 E3 假名）：整段跳过并写空格（假名映射已删）。
            // 处理多字节 UTF-8（2 字节 C2-DF、4 字节 F0+）
            // 的续字节会被误当 flag 解析，导致整帧余部静默截断。
            else {
                int extra = 1;
                if ((c0 & 0xF8) == 0xF0) {extra = 3;} // 4 字节序列
                else if ((c0 & 0xF0) == 0xE0) {extra = 2;      }  // 3 字节序列（E3 属此类）
                else {extra = 1;}// 2 字节序列
                if (i + extra > end) {
                    LOG_DISPLAY_WARN("UTF-8数据不完整");
                    break;
                }
                i += extra;
                out.ddram[cursor++] = ' ';
            }
        }

        // flag是0x01说明后面是一个自定义字符
        else if (flag == 0x01) {
            if (i + 8 > end) {  // 不够8字节数据不完整
                LOG_DISPLAY_WARN("自定义字符数据不足");
                break;
            }

            // 记录 CGRAM 定义并在帧缓冲中写入该槽位字符码
            // 8 字节点阵存进槽位（当前customCharIndex值的槽位）
            for (int j = 0; j < 8; j++) {
                out.cgram[customCharIndex][j] = raw[i++]; // i也自增后移取数据
            }
            out.cgramUsed[customCharIndex] = true; //标记当前槽已使用
            out.ddram[cursor++] = customCharIndex; // 当前光标记录当前槽位码并且自增后移

            // 循环使用 slot （槽位）
            customCharIndex = (customCharIndex + 1) % 8;
        }

        // 其他不知道什么垃圾
        else {
            LOG_DISPLAY_WARN("未知标志: 0x%02X", static_cast<unsigned int>(flag));
            break;
        }
    }

    if (loopCounter >= maxLoops) {LOG_DISPLAY_WARN("处理循环达到安全限制，可能存在数据异常");}
    return true;
}

// 入口函数（外部（tcp_stream）只调它，三步检查+转发）
uint8_t processIncoming(const uint8_t* raw, size_t fullLen)
{
    if (!s_enabled.load()) return 0;  // 判断开关

    LOG_DISPLAY_VERBOSE("Processing incoming data frame of length %u bytes",static_cast<unsigned int>(fullLen));

    DisplayFrame frame;
    if (!protocolParse(raw, fullLen, frame)) return 0; // 翻译字节帧
    FrameSink sink = s_frameSink.load(); // 读取当前存储的函数指针的值，存入局部变量 sink
    if (!sink) return 0;  // 没登记画屏函数直接返回
    return sink(frame); // 通过函数指针调用函数
}