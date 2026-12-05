#include "protocol.h"

#include <atomic>

#include "esp_task_wdt.h"

#include "logger.h"

namespace {

// 回调与开关可能由不同任务读写（组装根写、推流泵读）
std::atomic<FrameSink> s_frameSink{nullptr};
std::atomic<bool> s_enabled{true};

void protocolClearFrame(DisplayFrame& out)
{
    // 构建 32 字节帧缓冲（DDRAM） + 8 槽自定义字符（CGRAM）
    for (int k = 0; k < 32; k++) out.ddram[k] = ' ';
    for (int s = 0; s < 8; s++) {
        for (int b = 0; b < 8; b++) out.cgram[s][b] = 0;
        out.cgramUsed[s] = false;
    }
}

bool protocolValidateHeader(const uint8_t* raw, size_t fullLen, size_t& end)
{
    if (fullLen < 6) {  // 头(2) + 长度(1) + 帧率(2) + 最少1字节数据
        LOG_DISPLAY_WARN("数据包太短，无法解析");
        return false;
    }

    // 检查协议头
    if (raw[0] != 0xAA || raw[1] != 0x55) {
        LOG_DISPLAY_WARN("无效数据头");
        return false;
    }

    // 内嵌长度字节校验：调用方若传入多帧拼接缓冲，以 raw[2] 为解析上界防越界
    end = fullLen;
    if (raw[2] >= 6 && raw[2] < fullLen) {
        end = raw[2];
        LOG_DISPLAY_WARN("内嵌长度 %u < 缓冲长度 %u，按内嵌长度解析",
                         (unsigned)raw[2], (unsigned)fullLen);
    }
    return true;
}

bool protocolParseCharToken(const uint8_t* raw, size_t end, unsigned int& i,
                            DisplayFrame& out, uint8_t& cursor)
{
    if (i >= end) return false;
    uint8_t c0 = raw[i++];

    // ASCII 直接写入帧缓冲
    if (c0 < 0x80) {
        out.ddram[cursor++] = c0;
    }
    // UTF-8 multi-byte sequences: skip and write space.
    // 覆盖 2 字节 C2-DF、3 字节 E3 等、4 字节 F0+
    // 的续字节会被误当 flag 解析，导致整帧余部静默截断。
    else {
        int extra = 1;
        if ((c0 & 0xF8) == 0xF0) {
            extra = 3;       // 4 字节序列
        } else if ((c0 & 0xF0) == 0xE0) {
            extra = 2;       // 3 字节序列（E3 属此类）
        } else {
            extra = 1;       // 2 字节序列
        }
        if (i + extra > end) {
            LOG_DISPLAY_WARN("UTF-8数据不完整");
            return false;
        }
        i += extra;
        out.ddram[cursor++] = ' ';
    }
    return true;
}

bool protocolParseCustomCharToken(const uint8_t* raw, size_t end, unsigned int& i,
                                  DisplayFrame& out, uint8_t& cursor, uint8_t& customCharIndex)
{
    if (i + 8 > end) {
        LOG_DISPLAY_WARN("自定义字符数据不足");
        return false;
    }

    // 记录 CGRAM 定义并在帧缓冲中写入该槽位字符码
    for (int j = 0; j < 8; j++) {
        out.cgram[customCharIndex][j] = raw[i++];
    }
    out.cgramUsed[customCharIndex] = true;
    out.ddram[cursor++] = customCharIndex;

    // 循环使用 slot
    customCharIndex = (customCharIndex + 1) % 8;
    return true;
}

bool protocolParse(const uint8_t* raw, size_t fullLen, DisplayFrame& out) {
    protocolClearFrame(out);

    size_t end = 0;
    if (!protocolValidateHeader(raw, fullLen, end)) {
        return false;
    }

    unsigned int i = 5;          // 从数据体开始
    uint8_t customCharIndex = 0; // 自定义字符编号（0~7）
    uint8_t cursor = 0;          // 帧缓冲光标 0~31

    // 安全计数器，防止无限循环
    unsigned int loopCounter = 0;
    const unsigned int maxLoops = 1000; // 最大循环次数限制

    while (i < end && cursor < 32 && loopCounter < maxLoops) {
        loopCounter++;

        // 每处理10个字符就喂一次狗
        if (loopCounter % 10 == 0) {
            esp_task_wdt_reset();
        }
        uint8_t flag = raw[i++];
        if (flag == 0x00) {
            if (!protocolParseCharToken(raw, end, i, out, cursor)) break;
        }

        // 自定义字符
        else if (flag == 0x01) {
            if (!protocolParseCustomCharToken(raw, end, i, out, cursor, customCharIndex)) break;
        }

        else {
            LOG_DISPLAY_WARN("未知标志: 0x%02X", static_cast<unsigned int>(flag));
            break;
        }
    }

    if (loopCounter >= maxLoops) {
        LOG_DISPLAY_WARN("处理循环达到安全限制，可能存在数据异常");
    }
    return true;
}

} // namespace

void protocolSetFrameSink(FrameSink sink) {
    s_frameSink.store(sink);
}

void protocolSetEnabled(bool enabled) {
    s_enabled.store(enabled);
}

uint8_t processIncoming(const uint8_t* raw, size_t fullLen) {
    if (!s_enabled.load()) return 0;

    LOG_DISPLAY_VERBOSE("Processing incoming data frame of length %u bytes",
                        static_cast<unsigned int>(fullLen));

    DisplayFrame frame;
    if (!protocolParse(raw, fullLen, frame)) return 0;
    FrameSink sink = s_frameSink.load();
    if (!sink) return 0;
    return sink(frame);
}
