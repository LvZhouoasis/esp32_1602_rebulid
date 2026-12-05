# 1602A LCD WiFi

基于 ESP32-S3 的无线 1602A 显示屏，通过自定义协议接收数据帧并在 1602A LCD 上高速播放。**2.0.0 起全面迁移至 ESP-IDF + C++ 框架**，采用 FreeRTOS 双核任务架构，支持差分渲染、三级功耗管理和深度睡眠。

---

## 最新Release信息

- Version: **2.0.0(20A001)**
- 发布日期: **2026/04/18**
- 概要: 全面迁移至 ESP-IDF + C++ 框架

### 更新内容
- 重构: 从 PlatformIO + Arduino 框架迁移至 **ESP-IDF v6.1 + C++**，全面使用 FreeRTOS 双核任务模型。
- 重构: 采用组件化架构（`components/`），16 个独立组件通过回调机制解耦，互不依赖。
- 新功能: **差分渲染引擎**——LCD 双帧 DDRAM/CGRAM 对比，仅刷新变化的字符，大幅减少 I/O。
- 新功能: **三级功耗策略**（Performance / ConnectedBalanced / Standby），自动联动 CPU 频率锁、WiFi 省电模式和 TCP 服务起停。
- 新功能: **深度睡眠管理**——长按侧键进入深睡，RTC 时间跨睡眠恢复，唤醒后自动补时。
- 新功能: **推流泵任务**——TCP 接收、协议解析、帧缓冲队列、LCD 显示在独立核上运行，UI 不卡顿。
- 新功能: **声效队列**——无源蜂鸣器支持 Tone/Melody 异步播放，TCP 远程控制蜂鸣器。
- 新功能: **NTP 时间同步**——WiFi 连接后自动对时，RTC 时钟跨深睡恢复。
- 新功能: **串口 WiFi 配网 CLI**——`wifi set` / `wifi status` / `wifi reset` 等命令行管理。
- 优化: 按键扫描采用双任务模型（扫描 + 事件分发），支持短按/长按/进度上报，单槽进度邮箱防止事件丢失。
- 优化: LCD 驱动支持 4-bit 并行直写 + GPIO.out 寄存器级优化，覆盖层（overlay）帧备份与恢复。
- 优化: 日志系统支持模块化级别控制（SYSTEM/NETWORK/BUTTON/LCD/POWER 等 17 个模块）。

---

## 功能特性

- 支持 1602A LCD 显示英文和自定义字符（8×5 点阵，CGRAM）
- 差分渲染引擎，仅刷新变化字符，降低 I/O 开销
- 内置多页面菜单系统（时钟、番茄钟、设置、关于等）
- 三级功耗策略，自动平衡性能与续航
- 深度睡眠 + RTC 时间恢复
- WiFi STA 连接 + 串口 CLI 配网
- TCP 推流服务（0xAA55 自定义协议），支持粘包重组
- RGB LED（SK6812）实时状态指示
- 无源蜂鸣器声效队列（开机音、按键音、警告音、睡眠音）
- 四按键交互：左/右/中/侧键，支持短按/长按/进度条
- 电池电压 ADC 采样与电量显示
- NVS 配置持久化（音效开关等）

---

## 硬件需求

- ESP32-S3 开发板（ESP-IDF v6.1）
- 1602A LCD 显示屏（4-bit 并行接口）
- RGB LED（单颗 SK6812 / WS2812 兼容灯珠）
- 无源蜂鸣器
- 4 个按键：左 / 右 / 中 / 侧
- 电池（可选，ADC 电压采样）

---

## 软件依赖

- **ESP-IDF v6.1**（本工程使用 ESP-IDF + C++ 框架）
- FreeRTOS（ESP-IDF 内置）
- ESP-IDF 组件：`esp_pm`、`esp_wifi`、`esp_netif`、`esp_sntp`、`nvs_flash`、`driver/rmt`、`driver/ledc`、`driver/gpio`、`driver/adc`

---

## 编译与烧录

本项目使用 **ESP-IDF v6.1** 开发框架，面向 ESP32-S3 开发板。

### 环境准备

1. 安装 [ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/)
2. 设置 ESP-IDF 环境变量（运行 `export.bat` 或 `export.sh`）
3. 安装 USB 串口驱动

### 编译命令

```powershell
# 1. 设置 ESP-IDF 环境
call %IDF_PATH%\export.bat

# 2. 编译
idf.py build

# 3. 烧录
idf.py -p PORT flash

# 4. 查看串口日志
idf.py -p PORT monitor
```

### 版本管理

项目使用版本号管理：

- **版本号格式**：`主版本.次版本.修订版(构建版本)`
- **示例**：`2.0.0(20A001)`
- **版本文件**：`version.txt`
- **构建号规则**：`主版本号+次版本号` + 类型（A=Release / D=Debug）+ 构建序号

**版本脚本**：
```powershell
# 生成 Release 版本号
python .\script\set_version.py release

# 生成 Debug 版本号
python .\script\set_version.py debug
```

---

## 代码结构

```
├── main/                          # 主程序（组装层）
│   ├── app_main.cpp               # 入口：初始化 + 回调接线 + 推流泵任务
│   ├── power_policy.cpp           # 三级功耗策略（Performance/ConnectedBalanced/Standby）
│   └── power_policy.h
├── components/                    # 16 个独立组件
│   ├── logger/                    # 日志系统（模块化级别控制）
│   ├── button/                    # 按键扫描/去抖/长按检测（双任务模型）
│   ├── lcd_driver/                # 1602A LCD 驱动（4-bit 直写 + 差分渲染）
│   ├── buzzer/                    # 无源蜂鸣器（LEDC PWM + 声效队列）
│   ├── rgb_led/                   # SK6812 RGB LED（RMT 时序）
│   ├── battery_adc/               # 电池电压 ADC 采样
│   ├── config_store/              # NVS 配置持久化
│   ├── wifi_link/                 # WiFi STA + 串口 CLI 配网
│   ├── protocol/                  # 0xAA55 帧解析（文本/自定义字符）
│   ├── frame_buffer/              # 推流帧队列（入队/帧率控制/丢帧）
│   ├── tcp_stream/                # TCP 推流服务（粘包重组/心跳/TONE）
│   ├── time_sync/                 # NTP 对时 + RTC 时间恢复
│   ├── sleep_manager/             # 深度睡眠管理（钩子清理/唤醒源）
│   ├── menu/                      # 菜单系统（导航/状态栏/菜单树）
│   ├── ui/                        # UI 组件（进度条/动画/图标）
│   ├── apps/                      # 应用（时钟/番茄钟/设置/关于）
│   └── memory_utils/              # 内存工具（安全分配/RAII/堆信息）
├── script/                        # 版本管理脚本
├── api/espdislink/                # PC 端 Java 客户端库
├── version.txt                    # 版本信息
└── partitions.csv                 # 分区表
```

---

## 架构说明

### 双核任务模型

| 核心 | 任务 | 职责 |
|------|------|------|
| Core 0 | 按键扫描任务 | GPIO 扫描、去抖、长按检测 |
| Core 0 | 按键处理任务 | 事件分发、回调执行 |
| Core 0 | 菜单任务 | UI 渲染、导航、动态延时 |
| Core 1 | 推流泵任务 | TCP 接收、协议解析、帧显示、功耗管理 |
| Core 1 | TimeSync 任务 | NTP 同步 |
| Core 1 | Buzzer 任务 | 声效队列播放 |

### 组件解耦

组件之间**不直接依赖**，通过回调（函数指针）在组装层（`app_main.cpp`）接线：

```
protocol ──(FrameSink 回调)──→ lcd_driver
tcp_stream ──(ToneHandler 回调)──→ buzzer
button ──(ButtonCallbacks)──→ app_main（TCP 上报 / 深睡 / 返回）
```

### 差分渲染

LCD 驱动维护两帧 DDRAM/CGRAM 镜像（`hwFrame` vs `pendingFrame`），每帧对比后仅写入变化的字符，避免全屏刷新。

---

## 通信协议概览

本固件通过 TCP 接收数据帧并在 1602A LCD 上高速播放，由 `protocol` 模块负责解析。协议支持普通字符和自定义点阵字符的显示。

### 协议格式

#### 数据包结构

| 字节位置 | 字段名称 | 长度 | 说明 |
|---------|---------|------|------|
| 0-1 | 协议头 | 2 字节 | 固定值：`0xAA 0x55` |
| 2 | 数据长度 | 1 字节 | 数据体长度（不含头部） |
| 3-4 | 帧间隔 | 2 字节 | 帧率间隔（毫秒），高字节在前 |
| 5-N | 数据体 | 可变 | 显示内容数据 |

#### 数据体格式

数据体由多个数据块组成，每个数据块以标志字节开头：

**1. 普通字符块（标志：0x00）**

```
[0x00] [字符数据]
```

- 支持 ASCII 字符直接显示

**2. 自定义字符块（标志：0x01）**

```
[0x01] [8字节点阵数据]
```

- 8 字节点阵数据定义 8×5 像素的自定义字符
- 自动循环使用 8 个自定义字符槽（CGRAM 0-7）
- 每字节对应一行，低 5 位有效

### 使用示例

#### 示例1：显示普通文本 "Hello"

```
AA 55 06 00 64 00 48 00 65 00 6C 00 6C 00 6F
```

#### 示例2：显示自定义字符（笑脸）

```
AA 55 09 00 64 01 00 0A 0A 00 11 0E 00 00
```

### 性能特性

- 差分渲染，仅刷新变化字符
- 帧缓冲队列 + 帧率控制 + 丢帧策略
- 粘包/半包自动重组
- 心跳保活（0xAA55 0x02）
- TCP 远程蜂鸣器控制（TONE 帧）

---

## 历史更改记录

- 2025-11-20 (v1.0.0): 本次发布为 1.0.0 正式版本。
- 2025-11-22 (v1.0.1): 将web完全前后端分离并增强健壮性
- 2025-11-25 (v1.0.2): 重构WiFi配置处理并改进版本管理
- 2025-11-27 (v1.0.3): 实现配置管理器框架并添加完整测试套件
- 2025-12-16 (v1.0.4): 重构include路径并添加动画支持
- 2026-04-18 (v2.0.0): **全面迁移至 ESP-IDF + C++ 框架**。FreeRTOS 双核任务架构、组件化设计、差分渲染引擎、三级功耗策略、深度睡眠管理、推流泵任务、NTP 时间同步。

> Notes: 上述日志为本仓库近期主要改动的概览，更多细节请参阅 commit MSG和各个模块的注释。

---
