#pragma once

#include <cstdarg>  // 函数变参头文件
#include <string>

// 日志严重等级
enum LogLevel {
    LOG_LEVEL_NONE = 0,   // 不打印日志
    LOG_LEVEL_ERROR = 1,  // 错误日志
    LOG_LEVEL_WARN = 2,   // 警告日志
    LOG_LEVEL_INFO = 3,   // 信息日志（正常运行的关键节点，默认）
    LOG_LEVEL_DEBUG = 4,  // 调试日志（开发时使用）
    LOG_LEVEL_VERBOSE = 5,// 详细日志（最啰嗦）
};

// 日志模块类型
enum LogModule {
    LOG_MODULE_SYSTEM = 0, // 系统模块志
    LOG_MODULE_WIFI,       // WiFi模块志
    LOG_MODULE_TIME_SYNC,  // 时间同步模块志
    LOG_MODULE_WEATHER,    // 天气模块志
    LOG_MODULE_MENU,       // 菜单模块志
    LOG_MODULE_LCD,        // LCD模块志
    LOG_MODULE_BUTTON,     // 按钮模块志
    LOG_MODULE_JWT,        // JWT模块志
    LOG_MODULE_WEB,        // Web模块志
    LOG_MODULE_NETWORK,    // 网络模块志
    LOG_MODULE_MEMORY,     // 内存模块志
    LOG_MODULE_RGB,        // RGB模块志
    LOG_MODULE_DISPLAY,    // 显示模块志
    LOG_MODULE_CONFIG,     // 配置模块志
    LOG_MODULE_BATTERY,    // 电池模块志
    LOG_MODULE_SLEEP,      // 睡眠模块志
    LOG_MODULE_ALS,        // ALS模块志
    LOG_MODULE_MAX,        // 最大模块数
};

class Logger {
public:
    static void init(LogLevel defaultLevel = LOG_LEVEL_INFO);
    static bool shouldLog(LogModule module, LogLevel level);  // 闸门判断：这条日志该不该输出
    // 打印日志(不定参数)
    static void log(LogModule module, LogLevel level, const char* format, ...)  
        __attribute__((format(printf, 3, 4))); 
        // 告诉编译器"第 3 个参数是 printf 格式串，变参从第 4 个开始（检查第四个参数是否和第三个规定的类型一致）
    static void log(LogModule module, LogLevel level, const std::string& message); // 重载，消息已经是字符串，免去手动 .c_str() 转换
    static void logMemoryInfo(LogModule module = LOG_MODULE_MEMORY); // 打印堆的剩余/最小值/最大块

    static const char* moduleTag(LogModule module); // 把枚举翻译成短标签字符串 "btn" "lcd"
};

// ... + __VA_ARGS__：宏的变参转发——__VA_ARGS__ 代表"省略号吞进来的所有参数"，原样透传给 Logger::log
// 基础宏 5 个：LOG_ERROR / LOG_WARN / LOG_INFO / LOG_DEBUG / LOG_VERBOSE，都带 module 参数，级别常量分别对应
// 便捷宏 10 个：SYSTEM 和 BUTTON 两个模块 × 5 个级别，把上面的模块参数焊死

// 基础宏
#define LOG_ERROR(module, ...)   Logger::log(module, LOG_LEVEL_ERROR, __VA_ARGS__)
#define LOG_WARN(module, ...)    Logger::log(module, LOG_LEVEL_WARN, __VA_ARGS__)
#define LOG_INFO(module, ...)    Logger::log(module, LOG_LEVEL_INFO, __VA_ARGS__)
#define LOG_DEBUG(module, ...)   Logger::log(module, LOG_LEVEL_DEBUG, __VA_ARGS__)
#define LOG_VERBOSE(module, ...) Logger::log(module, LOG_LEVEL_VERBOSE, __VA_ARGS__)

// 便捷宏
#define LOG_BATTERY_ERROR(...)   LOG_ERROR(LOG_MODULE_BATTERY, __VA_ARGS__)
#define LOG_BATTERY_WARN(...)    LOG_WARN(LOG_MODULE_BATTERY, __VA_ARGS__)
#define LOG_BATTERY_INFO(...)    LOG_INFO(LOG_MODULE_BATTERY, __VA_ARGS__)
#define LOG_BATTERY_DEBUG(...)   LOG_DEBUG(LOG_MODULE_BATTERY, __VA_ARGS__)
#define LOG_BATTERY_VERBOSE(...) LOG_VERBOSE(LOG_MODULE_BATTERY, __VA_ARGS__)

#define LOG_SLEEP_ERROR(...)     LOG_ERROR(LOG_MODULE_SLEEP, __VA_ARGS__)
#define LOG_SLEEP_WARN(...)      LOG_WARN(LOG_MODULE_SLEEP, __VA_ARGS__)
#define LOG_SLEEP_INFO(...)      LOG_INFO(LOG_MODULE_SLEEP, __VA_ARGS__)
#define LOG_SLEEP_DEBUG(...)     LOG_DEBUG(LOG_MODULE_SLEEP, __VA_ARGS__)
#define LOG_SLEEP_VERBOSE(...)   LOG_VERBOSE(LOG_MODULE_SLEEP, __VA_ARGS__)

#define LOG_CONFIG_ERROR(...)    LOG_ERROR(LOG_MODULE_CONFIG, __VA_ARGS__)
#define LOG_CONFIG_WARN(...)     LOG_WARN(LOG_MODULE_CONFIG, __VA_ARGS__)
#define LOG_CONFIG_INFO(...)     LOG_INFO(LOG_MODULE_CONFIG, __VA_ARGS__)
#define LOG_CONFIG_DEBUG(...)    LOG_DEBUG(LOG_MODULE_CONFIG, __VA_ARGS__)
#define LOG_CONFIG_VERBOSE(...)  LOG_VERBOSE(LOG_MODULE_CONFIG, __VA_ARGS__)


#define LOG_DISPLAY_ERROR(...)   LOG_ERROR(LOG_MODULE_DISPLAY, __VA_ARGS__)
#define LOG_DISPLAY_WARN(...)    LOG_WARN(LOG_MODULE_DISPLAY, __VA_ARGS__)
#define LOG_DISPLAY_INFO(...)    LOG_INFO(LOG_MODULE_DISPLAY, __VA_ARGS__)
#define LOG_DISPLAY_DEBUG(...)   LOG_DEBUG(LOG_MODULE_DISPLAY, __VA_ARGS__)
#define LOG_DISPLAY_VERBOSE(...) LOG_VERBOSE(LOG_MODULE_DISPLAY, __VA_ARGS__)

#define LOG_RGB_ERROR(...)       LOG_ERROR(LOG_MODULE_RGB, __VA_ARGS__)
#define LOG_RGB_WARN(...)        LOG_WARN(LOG_MODULE_RGB, __VA_ARGS__)
#define LOG_RGB_INFO(...)        LOG_INFO(LOG_MODULE_RGB, __VA_ARGS__)
#define LOG_RGB_DEBUG(...)       LOG_DEBUG(LOG_MODULE_RGB, __VA_ARGS__)
#define LOG_RGB_VERBOSE(...)     LOG_VERBOSE(LOG_MODULE_RGB, __VA_ARGS__)

#define LOG_BUTTON_ERROR(...)    LOG_ERROR(LOG_MODULE_BUTTON, __VA_ARGS__)
#define LOG_BUTTON_WARN(...)     LOG_WARN(LOG_MODULE_BUTTON, __VA_ARGS__)
#define LOG_BUTTON_INFO(...)     LOG_INFO(LOG_MODULE_BUTTON, __VA_ARGS__)
#define LOG_BUTTON_DEBUG(...)    LOG_DEBUG(LOG_MODULE_BUTTON, __VA_ARGS__)
#define LOG_BUTTON_VERBOSE(...)  LOG_VERBOSE(LOG_MODULE_BUTTON, __VA_ARGS__)

#define LOG_LCD_ERROR(...)       LOG_ERROR(LOG_MODULE_LCD, __VA_ARGS__)
#define LOG_LCD_WARN(...)        LOG_WARN(LOG_MODULE_LCD, __VA_ARGS__)
#define LOG_LCD_INFO(...)        LOG_INFO(LOG_MODULE_LCD, __VA_ARGS__)
#define LOG_LCD_DEBUG(...)       LOG_DEBUG(LOG_MODULE_LCD, __VA_ARGS__)
#define LOG_LCD_VERBOSE(...)     LOG_VERBOSE(LOG_MODULE_LCD, __VA_ARGS__)

#define LOG_SYSTEM_ERROR(...)    LOG_ERROR(LOG_MODULE_SYSTEM, __VA_ARGS__)
#define LOG_SYSTEM_WARN(...)     LOG_WARN(LOG_MODULE_SYSTEM, __VA_ARGS__)
#define LOG_SYSTEM_INFO(...)     LOG_INFO(LOG_MODULE_SYSTEM, __VA_ARGS__)
#define LOG_SYSTEM_DEBUG(...)    LOG_DEBUG(LOG_MODULE_SYSTEM, __VA_ARGS__)
#define LOG_SYSTEM_VERBOSE(...)  LOG_VERBOSE(LOG_MODULE_SYSTEM, __VA_ARGS__)

#define LOG_WIFI_ERROR(...)      LOG_ERROR(LOG_MODULE_WIFI, __VA_ARGS__)
#define LOG_WIFI_WARN(...)       LOG_WARN(LOG_MODULE_WIFI, __VA_ARGS__)
#define LOG_WIFI_INFO(...)       LOG_INFO(LOG_MODULE_WIFI, __VA_ARGS__)
#define LOG_WIFI_DEBUG(...)      LOG_DEBUG(LOG_MODULE_WIFI, __VA_ARGS__)
#define LOG_WIFI_VERBOSE(...)    LOG_VERBOSE(LOG_MODULE_WIFI, __VA_ARGS__)

#define LOG_TIME_ERROR(...)      LOG_ERROR(LOG_MODULE_TIME_SYNC, __VA_ARGS__)
#define LOG_TIME_WARN(...)       LOG_WARN(LOG_MODULE_TIME_SYNC, __VA_ARGS__)
#define LOG_TIME_INFO(...)       LOG_INFO(LOG_MODULE_TIME_SYNC, __VA_ARGS__)
#define LOG_TIME_DEBUG(...)      LOG_DEBUG(LOG_MODULE_TIME_SYNC, __VA_ARGS__)
#define LOG_TIME_VERBOSE(...)    LOG_VERBOSE(LOG_MODULE_TIME_SYNC, __VA_ARGS__)

#define LOG_WEATHER_ERROR(...)   LOG_ERROR(LOG_MODULE_WEATHER, __VA_ARGS__)
#define LOG_WEATHER_WARN(...)    LOG_WARN(LOG_MODULE_WEATHER, __VA_ARGS__)
#define LOG_WEATHER_INFO(...)    LOG_INFO(LOG_MODULE_WEATHER, __VA_ARGS__)
#define LOG_WEATHER_DEBUG(...)   LOG_DEBUG(LOG_MODULE_WEATHER, __VA_ARGS__)
#define LOG_WEATHER_VERBOSE(...) LOG_VERBOSE(LOG_MODULE_WEATHER, __VA_ARGS__)

#define LOG_MENU_ERROR(...)      LOG_ERROR(LOG_MODULE_MENU, __VA_ARGS__)
#define LOG_MENU_WARN(...)       LOG_WARN(LOG_MODULE_MENU, __VA_ARGS__)
#define LOG_MENU_INFO(...)       LOG_INFO(LOG_MODULE_MENU, __VA_ARGS__)
#define LOG_MENU_DEBUG(...)      LOG_DEBUG(LOG_MODULE_MENU, __VA_ARGS__)
#define LOG_MENU_VERBOSE(...)    LOG_VERBOSE(LOG_MODULE_MENU, __VA_ARGS__)

#define LOG_JWT_ERROR(...)       LOG_ERROR(LOG_MODULE_JWT, __VA_ARGS__)
#define LOG_JWT_WARN(...)        LOG_WARN(LOG_MODULE_JWT, __VA_ARGS__)
#define LOG_JWT_INFO(...)        LOG_INFO(LOG_MODULE_JWT, __VA_ARGS__)
#define LOG_JWT_DEBUG(...)       LOG_DEBUG(LOG_MODULE_JWT, __VA_ARGS__)
#define LOG_JWT_VERBOSE(...)     LOG_VERBOSE(LOG_MODULE_JWT, __VA_ARGS__)

#define LOG_WEB_ERROR(...)       LOG_ERROR(LOG_MODULE_WEB, __VA_ARGS__)
#define LOG_WEB_WARN(...)        LOG_WARN(LOG_MODULE_WEB, __VA_ARGS__)
#define LOG_WEB_INFO(...)        LOG_INFO(LOG_MODULE_WEB, __VA_ARGS__)
#define LOG_WEB_DEBUG(...)       LOG_DEBUG(LOG_MODULE_WEB, __VA_ARGS__)
#define LOG_WEB_VERBOSE(...)     LOG_VERBOSE(LOG_MODULE_WEB, __VA_ARGS__)

#define LOG_MEMORY_ERROR(...)    LOG_ERROR(LOG_MODULE_MEMORY, __VA_ARGS__)
#define LOG_MEMORY_WARN(...)     LOG_WARN(LOG_MODULE_MEMORY, __VA_ARGS__)
#define LOG_MEMORY_INFO_MSG(...) LOG_INFO(LOG_MODULE_MEMORY, __VA_ARGS__)
#define LOG_MEMORY_DEBUG(...)    LOG_DEBUG(LOG_MODULE_MEMORY, __VA_ARGS__)
#define LOG_MEMORY_VERBOSE(...)  LOG_VERBOSE(LOG_MODULE_MEMORY, __VA_ARGS__)

#define LOG_NETWORK_ERROR(...)   LOG_ERROR(LOG_MODULE_NETWORK, __VA_ARGS__)
#define LOG_NETWORK_WARN(...)    LOG_WARN(LOG_MODULE_NETWORK, __VA_ARGS__)
#define LOG_NETWORK_INFO(...)    LOG_INFO(LOG_MODULE_NETWORK, __VA_ARGS__)
#define LOG_NETWORK_DEBUG(...)   LOG_DEBUG(LOG_MODULE_NETWORK, __VA_ARGS__)
#define LOG_NETWORK_VERBOSE(...) LOG_VERBOSE(LOG_MODULE_NETWORK, __VA_ARGS__)

#define LOG_ALS_ERROR(...)       LOG_ERROR(LOG_MODULE_ALS, __VA_ARGS__)
#define LOG_ALS_WARN(...)        LOG_WARN(LOG_MODULE_ALS, __VA_ARGS__)
#define LOG_ALS_INFO(...)        LOG_INFO(LOG_MODULE_ALS, __VA_ARGS__)
#define LOG_ALS_DEBUG(...)       LOG_DEBUG(LOG_MODULE_ALS, __VA_ARGS__)
#define LOG_ALS_VERBOSE(...)     LOG_VERBOSE(LOG_MODULE_ALS, __VA_ARGS__)

#define LOG_MEMORY_INFO()        Logger::logMemoryInfo()