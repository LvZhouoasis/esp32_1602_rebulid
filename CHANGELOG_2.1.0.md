# 版本档案 — v2.1.0

## 版本信息

| 项目 | 内容 |
|---|---|
| **版本号** | 2.1.0 |
| **基于分支** | 2.0.1 |
| **框架** | ESP-IDF v6.1 + C++ |
| **目标芯片** | ESP32-S3 |
| **固件大小** | ~0xe5ba0（约 925KB），分区余量 55% |

---

## 与 2.0.1 的主要区别

### 一、功能完整性恢复（防止误删有用的 API）

**问题**：2.0.1 的代码清理过程中，误将"当前无调用但属于组件完整能力"的 API 当作死代码删除了。

**恢复内容**：

| 组件 | 恢复项 | 说明 |
|---|---|---|
| **buzzer** | 69 个 NOTE_ 宏（C3~B6 全十二律 + 休止符） | 蜂鸣器完整的音符频率表 |
| | `buzzerSetVolume` / `buzzerGetVolume` | 音量调节 API |
| | `buzzerDoubleBeep` / `buzzerPlaySuccess` / `buzzerPlayBusy` | 多种音效 |
| | `buzzerPlayMelody` | 旋律播放 API（需要 NOTE_ 宏配合使用） |
| **rgb_led** | `RgbColors::Red` / `Green` / `White` / `Yellow` / `Cyan` | 完整调色板 |
| **memory_utils** | 整个组件（`MemoryManager` + `SafeBuffer`） | 内存安全分配/释放、RAII 缓冲区、堆信息查询 |
| **logger** | `LOG_MODULE_WEATHER` / `JWT` / `WEB` / `ALS` + 20 个宏 | 预留模块接口 |

**原则变更**：功能性完整性优先——即使当前没有调用方，组件应该提供的能力全部保留。只有确定不属于本项目功能（如假名映射）才移除。

---

### 二、安全修复

| 问题 | 位置 | 修复 |
|---|---|---|
| WiFi 明文密码硬编码 | `app_main.cpp` | 删除开发期凭据，改为注释提示串口配置 |

---

### 三、竞态/逻辑修复（6 项）

| 问题 | 位置 | 修复 |
|---|---|---|
| TCP 解析缓冲区无锁竞态 | `tcp_stream.cpp` | `tcpProcessRecvPackets` 加 MutexGuard，`tcpDisconnectClient` 清理收进锁内 |
| frameBufferClear 不重置播放状态 | `frame_buffer.cpp` | 清空时重置 `s_isDisplayingCache` / `s_lastDisplayTime` |
| 时钟未真正发起 NTP | `clock.cpp` | 加 `ensureTimeSyncTaskRunning()` 调用 |
| batteryAdcInit mutex 失败未拦 | `battery_adc.cpp` | 加空指针检查 |
| rgbLedInit RMT 资源泄漏 | `rgb_led.cpp` | 失败路径加 `rmt_del_channel`/`rmt_del_encoder` 回滚 |
| button lastRawLevel 数据竞态 | `button.cpp` | 读写纳入 `s_stateMux` 临界区 |

---

### 四、代码风格统一

| 改动 | 说明 |
|---|---|
| Logger 类 → 前缀自由函数 | `Logger::init()` → `loggerInit()`，统一 16 个组件的命名风格 |
| Animations/SystemIcons → 前缀自由函数 | `Animations::registerAnimation()` → `animationsRegister()` 等 |
| 匿名命名空间规范化 | 内部函数/结构体/变量全部移入 `namespace {}` |
| 头文件内部实现清理 | `handle*` 函数、`MenuContext`/`FramePacket` 等内部结构从 .h 移入 .cpp |
| C → C++ 现代化 | `#define`→`constexpr`、`typedef struct`→`struct`、`memset`→`x{}`、C 强转→`static_cast` |
| 日志输出英文化 | 中文日志消息改为英文 |
| LCD 字符简化 | 非 ASCII 直接替换为空格，删除 UTF-8 多字节解析 |

---

### 五、注释清理

删除所有 Arduino/旧版/已删特性对照说明（28 个文件）：
- `Arduino` / `FastLED` / `ArduinoJson` / `SPIFFS` / `BQ27421` 残留
- `旧 mydefine` / `旧代码` / `旧写法` / `旧版一致` 对照
- `假名映射` / `legacy kana` / `T6` 前缀
- 误导性注释修正（引脚定义位置、时区说明、库名等）

---

### 六、长函数拆分（提升可读性）

| 原函数 | 行数 | 拆出 helper 数 |
|---|---|---|
| `tcpStreamReceive` | 243 | 6 |
| `scanButtonsTask` | 129 | 3 |
| `processQueueItem` | 111 | 2 |
| `protocolParse` | 101 | 4 |
| `enterDeepSleep` | 93 | 5 |
| `wifiLinkInit` | 90 | 4 |
| `lcdInit` | 86 | 5 |

---

### 七、RGB 状态指示灯联动（新增）

| 状态 | 颜色 | 说明 |
|---|---|---|
| 低电量（<20%） | 红色慢闪 | 500ms 亮/灭 |
| TCP 推流中 | 青色常亮 | 有客户端连接 |
| WiFi 连接中 | 黄色闪烁 | 500ms 亮/灭 |
| WiFi 已连接 | 绿色常亮 | |
| WiFi 断开/失败 | 红色常亮 | |
| 空闲 | 蓝色常亮 | 默认 |

**功耗联动**：Performance=亮度 128、ConnectedBalanced=64、Standby=16、深睡=灭灯

**开关**：`kRgbStatusEnabled` 常量控制（app_main.cpp）

---

## 回退指南

如需回退到 2.0.1：
```bash
git checkout 2.0.1
```

如需回退到 2.0.0（仅版本说明文件）：
```bash
git checkout 2.0.0
```

**注意**：2.1.0 相比 2.0.1 的主要区别是**功能完整性恢复**和**安全/竞态修复**，回退会丢失这些修复。建议仅在 2.1.0 出现新问题时回退。

---

## 遗留问题（已知，未修复）

| 优先级 | 问题 |
|---|---|
| P2 | `brightness` 全局变量绕过互斥锁（多 .cpp 直接读写） |
| P2 | `setting.h` 函数名 `_toggleSoundEffects` 前导下划线（保留标识符风格） |
| P2 | `batteryAdcIsCharging` 启发式不准（电压 ≥4100mV 即判充电） |
| P2 | 时间有效性阈值三套并存（time_sync/clock/status_bar_renderer） |
| P3 | 长按 300/1800 参数三处字面量重复 |
| P3 | `menuLaunchRegisteredApp` 模板 `NetworkRequired` 参数是死的 |
