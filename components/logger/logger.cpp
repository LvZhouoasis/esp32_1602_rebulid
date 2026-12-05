#include "logger.h"

#include <cstdio>

#include "esp_heap_caps.h"
#include "esp_log.h"

namespace {

const char* kTags[LOG_MODULE_MAX] = {
    "sys",   // SYSTEM
    "wifi",  // WIFI
    "time",  // TIME_SYNC
    "wthr",  // WEATHER
    "menu",  // MENU
    "lcd",   // LCD
    "btn",   // BUTTON
    "jwt",   // JWT
    "web",   // WEB
    "net",   // NETWORK
    "mem",   // MEMORY
    "rgb",   // RGB
    "disp",  // DISPLAY
    "cfg",   // CONFIG
    "bat",   // BATTERY
    "sleep", // SLEEP
    "als",   // ALS
};

esp_log_level_t toEspLevel(LogLevel level)
{
    switch (level) {
        case LOG_LEVEL_NONE:    return ESP_LOG_NONE;
        case LOG_LEVEL_ERROR:   return ESP_LOG_ERROR;
        case LOG_LEVEL_WARN:    return ESP_LOG_WARN;
        case LOG_LEVEL_INFO:    return ESP_LOG_INFO;
        case LOG_LEVEL_DEBUG:   return ESP_LOG_DEBUG;
        case LOG_LEVEL_VERBOSE: return ESP_LOG_VERBOSE;
    }
    return ESP_LOG_INFO;
}

// 每模块独立级别（LOG_MODULE_MAX 个）。esp_log_writev 不做过滤，
// 级别闸门完全由 loggerShouldLog 负责，因此模块级必须在这里生效。
LogLevel s_moduleLevels[LOG_MODULE_MAX] = {
    LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO,
    LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO,
    LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO,
    LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO,
    LOG_LEVEL_INFO, LOG_LEVEL_INFO, LOG_LEVEL_INFO,
    LOG_LEVEL_INFO, LOG_LEVEL_INFO,
};

const char* loggerModuleTag(LogModule module)
{
    if (module < 0 || module >= LOG_MODULE_MAX) return "app";
    return kTags[module];
}

} // namespace

void loggerInit(LogLevel defaultLevel)
{
    for (int i = 0; i < LOG_MODULE_MAX; ++i) {
        s_moduleLevels[i] = defaultLevel;
        esp_log_level_set(kTags[i], toEspLevel(defaultLevel));
    }
}

bool loggerShouldLog(LogModule module, LogLevel level)
{
    if (module < 0 || module >= LOG_MODULE_MAX) return false;
    return level <= s_moduleLevels[module];
}

void loggerLog(LogModule module, LogLevel level, const char* format, ...)
{
    if (!loggerShouldLog(module, level)) return;

    // esp_log_writev 是裸通道（无前缀无换行，标准宏的前缀换行由宏自带），
    // 这里自行按 "E (12345) tag: msg\n" 标准样式输出，保证每条日志独立成行
    char msg[384];
    va_list args;
    va_start(args, format);
    vsnprintf(msg, sizeof(msg), format, args);
    va_end(args);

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
           loggerModuleTag(module), msg);
}

void loggerLog(LogModule module, LogLevel level, const std::string& message)
{
    loggerLog(module, level, "%s", message.c_str());
}

void loggerLogMemoryInfo(LogModule module)
{
    loggerLog(module, LOG_LEVEL_INFO,
        "heap: free=%u min_free=%u largest_block=%u",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}
