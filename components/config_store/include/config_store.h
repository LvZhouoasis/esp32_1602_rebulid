#pragma once

bool configStoreInit();  // 初始化 NVS 分区
bool configStoreSaveSoundEffects(bool enabled);  // 存音效开关（写进 Flash）
bool configStoreLoadSoundEffects(bool& enabled);  // 读音效开关（从 Flash 读出来）
