#pragma once

#include <cstdint>

struct BuzzerConfig {
    int gpio_num = 13;  // 无源蜂鸣器 GPIO（默认 GPIO13）
    uint8_t default_volume = 50; // 默认音量 (0-100)
    uint32_t pwm_freq = 2000;    // 上电默认PWM频率（Hz）
    int ledc_timer = 3;   // LEDC 定时器序号
    int ledc_channel = 6;   // LEDC 通道序号
};

void buzzerInit(const BuzzerConfig& cfg = {});  // 初始化函数

bool buzzerIsBusy();  // 获取蜂鸣器当前状态是不是在响（true=还在响）
void buzzerSetUiSoundEnabled(bool enabled); // 关掉蜂鸣器的使用
bool buzzerIsUiSoundEnabled();  // 查蜂鸣器是开还是关的状态


// 快捷音效函数
void buzzerBeep();          // 单声"嘀"（通用确认）
void buzzerPlayError();     // 低沉"嘟——"，操作失败/报错
void buzzerPlayWarning();   // 警告节奏（注意提醒）
void buzzerPlayStartup();   // 开机旋律
void buzzerPlayClick();     // 极短"嗒"	按键点击音（每按一下响）

// 指定频率+时长的单音——TCP TONE 帧（上位机远程让蜂鸣器响）就是调用该函数
void buzzerPlayTone(uint16_t frequency, uint16_t duration, uint8_t volume = 50);

void buzzerPlayNavigateSound(); // 轻"嗒"	菜单上下移动
void buzzerPlaySelectSound();   // 确认"嘀"	菜单确认/进入
void buzzerPlayBackSound();     // 返回"嘟"	菜单返回
void buzzerPlaySleepSound();    // 深睡前提示

// 音符频率定义（Hz）
// 基于标准音高 A4=440Hz 的十二平均律
#define NOTE_D4   294   ///< D4
#define NOTE_F4   349   ///< F4
#define NOTE_A4   440   ///< A4 (标准音高)
#define NOTE_C5   523   ///< C5
#define NOTE_E5   659   ///< E5
#define NOTE_G5   784   ///< G5
