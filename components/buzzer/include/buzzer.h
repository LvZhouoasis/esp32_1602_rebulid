#pragma once

#include <cstddef>
#include <cstdint>

/**
 * @file buzzer.h
 * @brief 无源蜂鸣器（LEDC PWM）音效组件：音效队列 + 后台任务非阻塞播放
 *
 * 快捷音效 API（buzzerBeep/buzzerPlay*）均为非阻塞入队，由 BuzzerTask 播放；
 * buzzerTone/buzzerNoTone 为直接驱动 PWM 的连续声接口。
 * 多任务可同时调用公共 API。
 */

struct BuzzerConfig {
    int gpio_num = 13;           ///< 无源蜂鸣器 GPIO（默认 GPIO13）
    uint8_t default_volume = 50; ///< 默认音量 (0-100)
    uint32_t pwm_freq = 2000;    ///< 上电默认 PWM 频率（Hz）
    int ledc_timer = 3;          ///< LEDC 定时器序号（默认 TIMER_3，避开 LCD 占用的定时器）
    int ledc_channel = 6;        ///< LEDC 通道序号（默认 CHANNEL_6）
};

void buzzerInit(const BuzzerConfig& cfg = {});
void buzzerTone(uint16_t frequency, uint8_t volume = 50);
void buzzerNoTone();
bool buzzerIsBusy();
void buzzerSetUiSoundEnabled(bool enabled);
bool buzzerIsUiSoundEnabled();

// 【恢复】默认音量设置/读取：快捷音效入队时取该音量作为播放音量
void buzzerSetVolume(uint8_t volume);   ///< 设置默认音量 (0-100)，越界自动钳位
uint8_t buzzerGetVolume();              ///< 获取当前默认音量 (0-100)

// ===== 快捷音效函数（非阻塞入队） =====

void buzzerBeep();
void buzzerPlayError();
void buzzerPlayWarning();
void buzzerPlayStartup();
void buzzerPlayClick();
void buzzerPlayTone(uint16_t frequency, uint16_t duration, uint8_t volume = 50);
void buzzerPlayNavigateSound();
void buzzerPlaySelectSound();
void buzzerPlayBackSound();
void buzzerPlaySleepSound();

// 【恢复】扩展快捷音效：双音提示 / 成功音 / 忙音 / 自定义旋律
void buzzerDoubleBeep();    ///< 双音提示（两声短促"嘀嘀"）
void buzzerPlaySuccess();   ///< 成功提示音（C5-E5-G5 上行三音）
void buzzerPlayBusy();      ///< 忙提示音（1500Hz 三连短音）
void buzzerPlayMelody(const uint16_t* notes, const uint16_t* durations, size_t length, uint8_t volume);  ///< 播放自定义旋律（非阻塞入队）

// ==============================
// 音符频率定义（Hz）
// 基于标准音高 A4=440Hz 的十二平均律，供内部音效使用
// ==============================

// 【恢复】完整音符表：第3~6八度（C3-B6），含升号/降号别名与休止符

// 第3八度（低音区）
#define NOTE_C3   131   ///< C3
#define NOTE_CS3  139   ///< C#3 / Db3
#define NOTE_Db3  139   ///< Db3 / C#3
#define NOTE_D3   147   ///< D3
#define NOTE_DS3  156   ///< D#3 / Eb3
#define NOTE_Eb3  156   ///< Eb3 / D#3
#define NOTE_E3   165   ///< E3
#define NOTE_F3   175   ///< F3
#define NOTE_FS3  185   ///< F#3 / Gb3
#define NOTE_Gb3  185   ///< Gb3 / F#3
#define NOTE_G3   196   ///< G3
#define NOTE_GS3  208   ///< G#3 / Ab3
#define NOTE_Ab3  208   ///< Ab3 / G#3
#define NOTE_A3   220   ///< A3
#define NOTE_AS3  233   ///< A#3 / Bb3
#define NOTE_Bb3  233   ///< Bb3 / A#3
#define NOTE_B3   247   ///< B3

// 第4八度（中央C所在八度）
#define NOTE_C4   262   ///< C4 (中央C)
#define NOTE_CS4  277   ///< C#4 / Db4
#define NOTE_Db4  277   ///< Db4 / C#4
#define NOTE_D4   294   ///< D4
#define NOTE_DS4  311   ///< D#4 / Eb4
#define NOTE_Eb4  311   ///< Eb4 / D#4
#define NOTE_E4   330   ///< E4
#define NOTE_F4   349   ///< F4
#define NOTE_FS4  370   ///< F#4 / Gb4
#define NOTE_Gb4  370   ///< Gb4 / F#4
#define NOTE_G4   392   ///< G4
#define NOTE_GS4  415   ///< G#4 / Ab4
#define NOTE_Ab4  415   ///< Ab4 / G#4
#define NOTE_A4   440   ///< A4 (标准音高)
#define NOTE_AS4  466   ///< A#4 / Bb4
#define NOTE_Bb4  466   ///< Bb4 / A#4
#define NOTE_B4   494   ///< B4

// 第5八度
#define NOTE_C5   523   ///< C5
#define NOTE_CS5  554   ///< C#5 / Db5
#define NOTE_Db5  554   ///< Db5 / C#5
#define NOTE_D5   587   ///< D5
#define NOTE_DS5  622   ///< D#5 / Eb5
#define NOTE_Eb5  622   ///< Eb5 / D#5
#define NOTE_E5   659   ///< E5
#define NOTE_F5   698   ///< F5
#define NOTE_FS5  740   ///< F#5 / Gb5
#define NOTE_Gb5  740   ///< Gb5 / F#5
#define NOTE_G5   784   ///< G5
#define NOTE_GS5  831   ///< G#5 / Ab5
#define NOTE_Ab5  831   ///< Ab5 / G#5
#define NOTE_A5   880   ///< A5
#define NOTE_AS5  932   ///< A#5 / Bb5
#define NOTE_Bb5  932   ///< Bb5 / A#5
#define NOTE_B5   988   ///< B5

// 第6八度
#define NOTE_C6   1047  ///< C6
#define NOTE_CS6  1109  ///< C#6 / Db6
#define NOTE_Db6  1109  ///< Db6 / C#6
#define NOTE_D6   1175  ///< D6
#define NOTE_DS6  1245  ///< D#6 / Eb6
#define NOTE_Eb6  1245  ///< Eb6 / D#6
#define NOTE_E6   1319  ///< E6
#define NOTE_F6   1397  ///< F6
#define NOTE_FS6  1480  ///< F#6 / Gb6
#define NOTE_Gb6  1480  ///< Gb6 / F#6
#define NOTE_G6   1568  ///< G6
#define NOTE_GS6  1661  ///< G#6 / Ab6
#define NOTE_Ab6  1661  ///< Ab6 / G#6
#define NOTE_A6   1760  ///< A6
#define NOTE_AS6  1865  ///< A#6 / Bb6
#define NOTE_Bb6  1865  ///< Bb6 / A#6
#define NOTE_B6   1976  ///< B6

// 休止符
#define NOTE_REST 0     ///< 静音/休止符
