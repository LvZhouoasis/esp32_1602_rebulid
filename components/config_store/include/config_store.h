#pragma once

/**
 * @file config_store.h
 * @brief 配置存储：基于 NVS 的键值持久化（ESP-IDF 官方方案）
 *
 * 设置项以键值对形式存入 NVS，
 * 无文件系统、无解析器、无外部依赖。
 */

bool configStoreInit();
bool configStoreSaveSoundEffects(bool enabled);
bool configStoreLoadSoundEffects(bool& enabled);
