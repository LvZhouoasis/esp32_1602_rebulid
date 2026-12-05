#include "logger.h"

#include <cstdio>

#include "esp_heap_caps.h"
#include "esp_log.h"

// 匿名命名空间(把里面的东西锁死在本文件内，别的 .cpp 看不见、链接不到, 也叫静态变量，预防命名冲突)
namespace {

// 标签
const char* kTags[LOG_MODULE_MAX] = {
    "sys",
    "wifi",
    "time",
    "wthr",
    "menu",
    "lcd",
    "btn",
    "jwt",
    "web",
    "net",
    "mem",
    "rgb",
    "disp",
    "cfg",
    "bat",
    "sleep",
    "als",
};

// 翻译自定义的日志枚举类型为esp官方的
esp_log_level_t toEspLevel(LogLevel level)
{
    switch (level){
        case LOG_LEVEL_NONE:    return ESP_LOG_NONE;
        case LOG_LEVEL_ERROR:   return ESP_LOG_ERROR;
        case LOG_LEVEL_WARN:    return ESP_LOG_WARN;
        case LOG_LEVEL_INFO:    return ESP_LOG_INFO;
        case LOG_LEVEL_DEBUG:   return ESP_LOG_DEBUG;
        case LOG_LEVEL_VERBOSE: return ESP_LOG_VERBOSE;
    }
    return ESP_LOG_INFO;
}

// 每个模块自己的日志级别存储表，也用这个初始化每一个模块的日志等级。一个下标对应一个模块的"开关档位"。用枚举数量作为数组大小
LogLevel s_moduleLevels[LOG_MODULE_MAX] = {
    LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO,
    LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO,
    LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO,
    LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO,
    LOG_LEVEL_INFO,
};

}

// 初始化
void Logger::init(LogLevel defaultLevel)
{
    for(int i = 0; i < LOG_MODULE_MAX; i++){
        s_moduleLevels[i] = defaultLevel;  // 保存设置到模块日志等级数组
        esp_log_level_set(kTags[i], toEspLevel(defaultLevel));  // 设置esp日志等级
    }
}

// 闸门判断：级别数值小于等于阈值（即严重程度不低于阈值）才输出
bool Logger::shouldLog(LogModule module, LogLevel level)
{
    if (module < 0 || module >= LOG_MODULE_MAX) return false;
    return level <= s_moduleLevels[module];
}

// 返回当前模块的标签
const char* Logger::moduleTag(LogModule module)
{
    if (module < 0 || module >= LOG_MODULE_MAX) return "app";
    return kTags[module];
}

void Logger::log(LogModule module, LogLevel level, const char* format, ...)
{
    if (!shouldLog(module, level)) return; // 低于日志等级，不输出

    char msg[384];  // 用于存储格式化后的日志字符串
    va_list args;  // 声明一个游标（可以想象成一个取货夹子）专门在变参中取货
    va_start(args, format);  // 把游标放到货架起点也就是参数format后面,“...”的第一个参数
    vsnprintf(msg, sizeof(msg), format, args);  // 格式化字符串，将变参中的数据填充到格式串中，但是不直接打印到串口
    va_end(args);  // 游标指向最后一个参数，结束取货，释放

    char levelChar = 'I';
    switch (level) {
        case LOG_LEVEL_ERROR:   levelChar = 'E'; break;
        case LOG_LEVEL_WARN:    levelChar = 'W'; break;
        case LOG_LEVEL_INFO:    levelChar = 'I'; break;
        case LOG_LEVEL_DEBUG:   levelChar = 'D'; break;
        case LOG_LEVEL_VERBOSE: levelChar = 'V'; break;
        default: break;
    }
    printf("%c (%u) %s: %s\n", levelChar, (unsigned)esp_log_timestamp(),
           moduleTag(module), msg);
    /*
    I (12345) btn: short press: LEFT
    │   │     │    │
    │   │     │    └─ 第2步格式化好的正文
    │   │     └────── moduleTag 翻译的标签
    │   └──────────── 毫秒时间戳
    └──────────────── 级别字母
    */
}

// 重构
void Logger::log(LogModule module, LogLevel level, const std::string& message)
{
    log(module, level, "%s", message.c_str());
}

// 打印堆的剩余/最小值/最大块
void Logger::logMemoryInfo(LogModule module)
{
    log(module, LOG_LEVEL_INFO,
        "heap: free=%u min_free=%u largest_block=%u",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}