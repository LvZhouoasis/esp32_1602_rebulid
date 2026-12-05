# MIMO-esp32-s3_rebuild 代码审查与修 Bug 方案

> 审查范围:全仓库(固件 C++ / Java 上位机 SDK / PlatformIO 配置 / 脚本 / 测试)。
> 审查基准:espressif32@6.9.0(arduino-esp32 2.0.17,ESP-IDF 4.4)。
> 关键框架行为(ledcWriteTone 分辨率、WiFiServer::begin/end、ESP32-S3 ADC 通道映射、configTime 对 TZ 的覆写、analogReadMilliVolts 失败返回值)均已对照 2.0.17 / IDF 4.4 源码逐一核实。
> 本文档只给方案,不改代码。
> **修订记录**:
> - 第二轮审查(用户第一轮修复后)——已修复项标记 ✅(保留原文),回归与新问题编入 BUG-34~40(见第四节);
> - 第三轮审查(用户第二轮修复 + BUGFIX_REPORT.md 之后)——BUG-34~39 全部确认修复 ✅,BUG-33 修复引入新回归 BUG-41,另发现 BUG-42/43(见第五节)。

---

## 一、项目概况(审查结论)

- **功能**:ESP32-S3 + HD44780 1602 字符 LCD 的无线低时延显示终端。上位机(Java SDK)通过 TCP(端口 13000)以自定义二进制协议(0xAA55 帧头)推差分渲染帧;设备端 FreeRTOS 多任务:Core0 跑 UI/菜单/按键扫描,Core1(loopTask)跑网络收包 + 帧缓冲播放;三级功耗管理(Performance / ConnectedBalanced / Standby)+ 深睡(电源键长按 1.8s)。
- **总体评价**:差分渲染内核(lcdRenderDiff)、接收缓冲区 lazy compaction、断连去抖、追帧限速等设计相当扎实。

### 第二轮审查结论(2026-09,修复后复检)

- 原始 33 个 bug 中 **20 个已修复且修复质量总体到位**(逐条核对了修复代码,含版本脚本、状态栏、ADC、LCD 互斥、按键请求标志、蜂鸣器 10-bit、时区模型、菜单栈弹出等)。
- 但发现:
  1. **1 个修复引入了回归**(BUG-15 的时区修复不完整 → 新 BUG-34:`configTime(0,0)` 会把 TZ 覆写为 UTC,NTP 之后所有时间显示慢 8 小时);
  2. **1 个修复存在竞态**(BUG-16 的深睡等待 → 新 BUG-35:`buzzerBusy` 出队后才置位,等待循环第一次判断几乎必然为 false);
  3. **1 个修复带出硬件约束问题**(BUG-4 改用 GPIO14=ADC2 → 新 BUG-36:WiFi 活跃期 ADC2 读取失败返回 0,会毒化电压缓存,状态栏显示 "DC"/0%);
  4. **2 个 BUG-6 锁方案的残留口子**(BUG-37/38);
  5. Java 上位机侧 4 个 bug(BUG-10/11/12/13)完全未动。

### 第三轮审查结论(用户第二轮修复后)

- BUG-34~39 **全部确认修复**(逐条核对:configTzTime、buzzerBusy 入队置位 + 30ms 预延迟、ADC 0 值过滤 + last-good 回退 + "--" 分支、lcdCreateChar 加锁、pop 检查进锁、死代码清理)。menu.cpp 新用的 `buttonCount` 经 menu.h → button.h 可见,编译无问题。
- 但发现:BUG-33 修复引入一个**新的可见回归**(BUG-41:深睡前 RGB 熄灯失效,SK6812 保持最后颜色直到唤醒);BUG-35 修复留有一个 μs 级残余窗口(BUG-42);清理清单还剩一条死宏(BUG-43)。
- 未修复项维持:BUG-10/9/11/12/13/22/25/26/32/40(与 BUGFIX_REPORT.md 第四节一致)。
- ⚠️ BUGFIX_REPORT.md 本身有两处小笔误:第四节标题写"未修复清单(7 项)"但表里列了 10 行;第二节"已修复清单"P1 表里混入一行"BUG-10 **未修复**"。建议顺手修正,避免评审时被误读。

---

## 二、Bug 总览表

| 编号 | 严重度 | 位置 | 问题一句话 | 状态 |
|------|--------|------|-----------|------|
| BUG-1 | **P0 编译阻断** | src/menu/status_bar_renderer.cpp | 引用已删除的 BQ27421 电量计符号,全项目无定义,编译失败 | ✅ 已修复 |
| BUG-2 | **P0 编译阻断** | script/genrate_version.py | version.txt 从未提交,新克隆必构建失败 | ✅ 已修复(version.txt 尚未 git add,见 BUG-39) |
| BUG-3 | **P0 编译阻断** | test/common/test_init.h:15 | 调用已删除的 initKanaMap(),测试环境编译失败 | ✅ 已修复 |
| BUG-4 | **P1 硬件级** | include/hardware/battery_adc.h | ADC1_CHANNEL_3 在 S3 上是 GPIO4(=LCD_D5),不是 GPIO14;既测不到电池电压,还劫持了 LCD 数据线 | ✅ 已修复(引入 ADC2 风险 → BUG-36) |
| BUG-6 | **P1 并发** | button.cpp / lcd_driver.cpp / main.cpp | LCD 渲染无互斥,3 个任务并发写 GPIO 和帧缓存 | ✅ 已修复(残留口子 → BUG-37/38) |
| BUG-7 | **P1 并发** | button.cpp → menu.cpp | menuHandleBackAction 在按键扫描任务里直接改菜单状态,与 _menuTask 数据竞争 | ✅ 已修复 |
| BUG-10 | **P1 协议** | api/espdislink/EspDisLink.java:95 | 设备发 "KEY_PRESS:xx",Java 只认 "KEY:",按键回调永远不触发 | ❌ 未修复 |
| BUG-14 | **P1 功能** | src/hardware/buzzer.cpp | ledcWriteTone 把通道重配为 10-bit,随后按 8-bit 写 duty,音量只有设计值 1/4 | ✅ 已修复 |
| BUG-15 | **P1 逻辑** | status_bar_renderer.cpp / time_manager.cpp | TZ(+8)与手动 +8 双重叠加,特定路径时间快 8 小时 | ⚠️ 部分修复(引入回归 → BUG-34) |
| BUG-16 | P2 | button.cpp | 深睡提示音(约 600ms)只等 120ms 就深睡,声音被截断 | ⚠️ 已修但有竞态(→ BUG-35) |
| BUG-17 | P2 | menu.cpp | CENTER 退应用不弹菜单历史栈,之后"返回"要多按一次 | ✅ 已修复 |
| BUG-9 | P2 | lcd_driver.cpp | 覆盖层备份只有一层,两个长按叠加时恢复错画面 | ❌ 未修复 |
| BUG-11 | P2 | EspDisLink.java | sendIfChanged 的去重缓存跨重连不清空,重连后同内容帧被吞 | ❌ 未修复 |
| BUG-18 | P2 | config_manager.cpp | getLastErrorString 忽略入参,switch 了 lastError | ✅ 已修复 |
| BUG-24 | P2 | buzzer.cpp | buzzerPlayBackSound 阻塞调用者 30ms 且绕过队列 | ✅ 已修复 |
| BUG-8 | P3 | menu.cpp:170 / main.cpp | WiFiServer begin/end 跨任务无锁(2.0.17 下实测无害,语义应理顺) | ❌ 未修复(可选) |
| BUG-19 | P3 | menu.cpp | 按键循环上限写 5,实际按钮 4 个 | ✅ 已修复(硬编码 4,见 BUG-39) |
| BUG-20 | P3 | battery_adc.cpp | adc1_get_raw 返回 -1 未过滤,累加进无符号和 | ✅ 已修复(随 BUG-4 一并) |
| BUG-21 | P3 | about.cpp | About 页内容为旧项目残留(N8/128MB/AP+Web/JWT 等全错) | ✅ 已修复 |
| BUG-22 | P3 | icons.h vs icons.cpp | 头文件 extern 声明与实现名不一致(batteryFullIcon、sunnyLeft 等),一用即链接失败 | ❌ 未修复 |
| BUG-23 | P3 | lcd_driver.cpp | lcdCreateChar 不判空指针,icons.cpp getIcon 未知名返回 nullptr | ✅ 已修复 |
| BUG-25 | P3 | wifi_config_manager.* 等 | 死代码:WifiConfigManager 全文件、menuReturnToCurrentSubMenu、isReadyToDisplay、天气/风向图标 | ❌ 未修复 |
| BUG-26 | P3 | serial_wifi.cpp | 超长行截断后残余字符拼接成新命令;SSID/密码不能含空格 | ❌ 未修复 |
| BUG-27 | P3 | sleep_manager.cpp | 背光渐暗循环 256 次实际 26 次就到 0,白等 2.3s | ✅ 已修复 |
| BUG-28 | P3 | battery_adc.cpp | batteryAdcIsCharging 依赖可能未更新的缓存值 | ✅ 已修复(失败时毒化缓存 → BUG-36) |
| BUG-29 | P3 | protocol.h vs protocol.cpp | 声明 size_t、定义 unsigned int(恰好同宽,应统一) | ✅ 已修复 |
| BUG-31 | P3 | protocol.cpp | 长度校验允许 5 字节空数据帧,与注释不符 | ✅ 已修复 |
| BUG-32 | P3 | clock.cpp | 时间未同步时进时钟立即被踢出,UX 问题 | ❌ 未修复 |
| BUG-12 | P3 | TcpTransport.java | send 与 close 竞态可 NPE | ❌ 未修复 |
| BUG-13 | P3 | LcdRenderer.java | emoji 等代理对字符宽度计算与设备显示不一致 | ❌ 未修复 |
| BUG-33 | P3 | rgb_led.cpp | FastLED.show() 在 _rgbTask 与 updateColor 调用者之间无互斥 | ✅ 已修复 |
| **BUG-34** | **P1 回归** | time_manager.cpp:129 | `configTime(0,0)` 会把 TZ 覆写为 "UTC0DST0",NTP 之后所有时间显示慢 8 小时(BUG-15 修复不完整) | ✅ 已修复(改 configTzTime) |
| **BUG-35** | **P2 回归** | button.cpp:154-158 / buzzer.cpp:79 | 深睡提示音等待循环竞态:`buzzerBusy` 出队后才置位,首次检查几乎必然 false,循环被跳过 | ✅ 已修复(残余 μs 窗口 → BUG-42) |
| **BUG-36** | **P2** | battery_adc.cpp:22-39 | ADC2 读取失败时 `analogReadMilliVolts` 返回 0,毒化电压缓存 → 状态栏显示 "DC"/0%,充电判断失效 | ✅ 已修复 |
| **BUG-37** | **P3** | lcd_driver.cpp:392 | lcdCreateChar 仍是唯一未加锁的公开写路径(BUG-6 残留) | ✅ 已修复 |
| **BUG-38** | **P3** | lcd_driver.cpp:546-549 | lcdPopOverlayFrame 的 valid 检查在锁外,TOCTOU(BUG-6 残留) | ✅ 已修复 |
| **BUG-39** | **P3 清理** | 多处 | 第二轮遗留清理:8-bit duty 函数成死代码、version.txt 未 git add、DC_PLUG_PIN 等附带清理未做 | ✅ 已修复(GMT_OFFSET_HOUR 成死宏 → BUG-43) |
| **BUG-40** | **P3 补录** | pomodoro.cpp:100,115 | 番茄钟绕过去抖直接读按键 + alertPhaseSwitch 阻塞 _menuTask 1.44s(上轮发现漏编号) | ❌ 未修复 |
| **BUG-41** | **P2 回归** | sleep_manager.cpp:80 / rgb_led.cpp | 深睡前 `updateBrightness(0)` 只改状态不再立即 show,_rgbTask 200ms 轮询赶不上深睡时序 → RGB 灯深睡期间保持点亮(BUG-33 修复引入) | 🆕 新增 |
| **BUG-42** | **P3** | buzzer.cpp:292-294 | buzzerBusy 在相邻两个音效之间有 μs 级 false 负窗口,深睡等待循环理论上可提前退出 | 🆕 新增 |
| **BUG-43** | **P3 清理** | mydefine.h:143 等 | GMT_OFFSET_HOUR 成死宏;version.txt 仍未 git add;BUGFIX_REPORT.md 两处数字不一致 | 🆕 新增 |

---

## 三、逐项修复方案(第一轮,含修复状态)

### BUG-1【P0】status_bar_renderer.cpp 引用已删除的电量计接口 —— 编译失败

> **状态:✅ 已修复**(第二轮确认:status_bar_renderer.cpp:103-105 / 119-121 已改用 `batteryAdcReadPercent()`/`batteryAdcReadVoltageMv()`,:170 电压区间判断,:178 充电判断改 `batteryAdcIsCharging()`。遗留两点:①建议的"--"回退分支未实施(见 BUG-36 第 2 条);②`s_cachedCurrentBattery_mA` 字段仍在写 0 但已无人读,见 BUG-39。)

**位置**:
- [src/menu/status_bar_renderer.cpp:108-110](src/menu/status_bar_renderer.cpp#L108-L110)(修复前行号)
- [src/menu/status_bar_renderer.cpp:127-129](src/menu/status_bar_renderer.cpp#L127-L129)(修复前行号)
- [src/menu/status_bar_renderer.cpp:175](src/menu/status_bar_renderer.cpp#L175)(修复前行号)

**原现状代码**:
```cpp
// 108-110(127-129 同):
s_cachedBatterySOC = readStateOfCharge();
s_cachedCurrentBattery_mA = readAverageCurrent();
s_cachedBatteryVoltage_mV = readVoltage();
// 175:
if (isfuelICConnected && s_cachedBatteryVoltage_mV < 4500) {
```

**根因**:这四个符号属于旧版 BQ27421 电量计方案(原 fuel gauge 模块),大创版重写时该模块被 `battery_adc.cpp` 取代并删除,但状态栏渲染器没跟着改。全仓库(含所有头文件)对 `isfuelICConnected / readStateOfCharge / readAverageCurrent / readVoltage` 零定义零声明 → 链接直接失败。**仓库当前状态任何环境都编译不过**,这是提交前未做一次完整构建的直接证据。

**修复方案**(已按此实施):
1. 两处缓存刷新改为 ADC 方案;2. 175 行电压区间判断;3. 充电图标判据;4. 电压为 0 时显示 "--"(此项未实施,并入 BUG-36)。

---

### BUG-2【P0】version.txt 从未提交 —— 新克隆构建必失败

> **状态:✅ 已修复**(第二轮确认:script/genrate_version.py 已加兜底输出默认版本并 `SystemExit(0)`;仓库根目录已创建 version.txt(1.1.0 / dachuang-r1)。⚠️ 注意:version.txt 目前是 **未跟踪文件**(git status 显示 `??`),需要 `git add version.txt` 才能真正解决"新克隆构建失败",见 BUG-39。)

**位置**:[script/genrate_version.py:3-6](script/genrate_version.py#L3-L6)(修复前行号);触发点 [platformio.ini:27](platformio.ini#L27)、[platformio.ini:55](platformio.ini#L55)、[platformio.ini:115](platformio.ini#L115)

**原现状代码**:
```python
if not os.path.exists(version_file_path):
    raise FileNotFoundError("version.txt 文件不存在,请先运行 set_version.py 设置版本号。")
```

**根因**:`version.txt` 由 `script/set_version.py` 本地生成,但从未 `git add`(.gitignore 也没有它,说明不是有意忽略)。三个环境的 `build_flags` 都会执行该脚本 → FileNotFoundError → 构建中止。

**修复方案**(已按此实施):脚本兜底 + 本地创建 version.txt;剩余动作是提交该文件。

---

### BUG-3【P0】test_init.h 调用已删除的 initKanaMap() —— 测试环境编译失败

> **状态:✅ 已修复**(第二轮确认:test/common/test_init.h 中该行已删除。)

**位置**:[test/common/test_init.h:15](test/common/test_init.h#L15)(修复前行号)

**根因**:lcd_driver.cpp 注释"大创版:移除假名映射"——`initKanaMap()` 随旧代码删除,测试初始化没同步。

**修复方案**:删除该行(已实施)。

---

### BUG-4【P1·硬件级】电池 ADC 通道错误 —— 实测 GPIO4(LCD_D5),且劫持 LCD 数据线

> **状态:✅ 已修复**(第二轮确认:采用方案 A——battery_adc.h 删除 BATTERY_ADC_CHANNEL 宏并修正注释;battery_adc.cpp 改用 `analogReadMilliVolts(BATTERY_ADC_PIN)`,GPIO14 现按 ADC2_CH3 映射,不再劫持 LCD_D5。⚠️ 引入新关注点:GPIO14 属 ADC2,WiFi 活跃期读取可能失败且失败时返回 0 → BUG-36;"附带清理"(mydefine.h 的 DC_PLUG_PIN / LCD_CTL 注释)未做 → BUG-39。)

**位置**:[include/hardware/battery_adc.h:21](include/hardware/battery_adc.h#L21)(修复前行号)

**原现状代码**:
```cpp
#define BATTERY_ADC_PIN         14      ///< 电池分压 ADC 引脚
#define BATTERY_ADC_CHANNEL     ADC1_CHANNEL_3  ///< ADC1 通道(GPIO14)   ← 注释是错的
```

**根因**(已对照 ESP-IDF 4.4 `soc/esp32s3/include/soc/adc_channel.h` 确认):
```c
#define ADC1_GPIO4_CHANNEL     ADC1_CHANNEL_3   // S3 上 ADC1_CH3 = GPIO4
#define ADC2_GPIO14_CHANNEL    ADC2_CHANNEL_3   // GPIO14 = ADC2_CH3
```
即 **ESP32-S3 上 `ADC1_CHANNEL_3` 对应 GPIO4,不是 GPIO14**。分压电阻焊在 GPIO14,而代码初始化/读取的是 GPIO4 的 ADC1 通道。

**双重后果**:
1. `adc1_config_channel_atten(ADC1_CHANNEL_3, ...)` 会把 **GPIO4(= LCD_D5)重配置为模拟输入**,断开其数字输出路径 → LCD 4-bit 数据线的高半字节缺一位 → **整个 LCD 显示乱码**。
2. `batteryAdcReadVoltageMv()` 读到的是 LCD_D5 线上的电平,电量百分比全是垃圾值。

**修复方案**(方案 A 已实施):改用 Arduino 统一 API `analogReadMilliVolts(14)`(内部自动做引脚→通道映射和校准);方案 B(换 adc2_* 底层 API)备选。

**附带清理**(未做,并入 BUG-39):mydefine.h 的 `DC_PLUG_PIN 14`(与电池 ADC 同脚且无引用)、`LCD_CTL 18` 的错误注释。

**验证**:LCD 显示恢复正常;电压读数合理(ADC2/WiFi 相关风险见 BUG-36)。

---

### BUG-6【P1·并发】LCD 渲染无互斥 —— 三个任务并发写 LCD

> **状态:✅ 已修复**(第二轮确认:lcd_driver.cpp 增加 `s_lcdMutex` + `_lcdLock/_lcdUnlock`;`lcdRenderDiff` 拆分为公开加锁壳 + `_lcdRenderDiffUnlocked` 内部版;`_flushPendingFrame` 改调内部版;lcdText/lcdClear/lcdCreateCharAuto/lcdDisChar/lcdDisCustom/lcdPrint/PushOverlay/PopOverlay 均已加锁;死锁自查通过——所有持锁函数只调用内部不加锁版本。⚠️ 两个残留口子:lcdCreateChar 未加锁(BUG-37)、lcdPopOverlayFrame 锁外检查(BUG-38)。)

**位置**(全部写入路径):
- **scanButtonsTask**(Core0):button.cpp(lcdPushOverlayFrame/lcdClear/_renderSleepProgress);sleep_manager.cpp(enterDeepSleep 的 lcdText)
- **loopTask**(Core1):playbuffer → protocol.cpp `lcdRenderDiff`(推流路径)
- **_menuTask**(Core0):菜单/应用全部 lcdText/lcdCreateCharAuto 等

**原现状**:唯一的防护是 `powerKeyOverlayActive` 标志,但这是典型 TOCTOU。

**后果**:
- `_gpioWrite` 对 `GPIO.out` 读-改-写,两条指令流交错 → LCD 控制器收到"半条命令";由于差分渲染只重写变化单元格,**花屏会持续存在直到整屏重画**。
- `s_hwFrame / s_pendingFrame / currentCharSlot` 被多核并发读写,属 C++ 数据竞争(UB)。

**修复方案**(已按此实施):lcd_driver 内部互斥——创建 `s_lcdMutex`;公开/内部函数拆分避免自锁死锁;所有公开渲染入口加锁;`lcdClear` 改为直接复位 `lcdCursor/currentCharSlot`(等价于原 lcdResetCursor/lcdResetCharSlot)。

**为什么不用"单一渲染任务"方案**:把所有渲染收敛到一个任务更彻底,但要动 menu/app/button/protocol 四层调用方式,风险大;互斥锁方案 90% 改动落在 lcd_driver.cpp 一个文件里。

---

### BUG-7【P1·并发】menuHandleBackAction 在扫描任务上下文执行 —— 与 _menuTask 数据竞争

> **状态:✅ 已修复**(第二轮确认:menu.cpp:46 定义 `volatile bool s_menuBackRequested`;menu.h:92 extern 声明;button.cpp:173 短按只置位;_menuTask 主循环(menu.cpp:531-534)在 `statusBarRendererTick()` 之后、`if (inMenuMode)` 之前消费——无线模式下也能返回主菜单,位置正确。时延最多 120ms,可接受。)

**位置**:[button.cpp:170](src/hardware/button.cpp#L170)(修复前行号) → [menu.cpp:326-362](src/menu/menu.cpp#L326-L362)

**原现状代码**:
```cpp
menuHandleBackAction();     // ← 在 scanButtonsTask(Core0)里直接执行
```

**根因**:`menuHandleBackAction` 会写 `s_menuContext`、`s_menuHistoryDepth`、`s_currentHandler`、`inMenuMode`、`wirelessScreenActive`,与 `_menuTask` 读写同一批变量 → 菜单栈损坏、返回后界面错乱。

**修复方案**(已实施):请求标志 + _menuTask 消费(方案细节见第一轮原文,不再赘述)。

---

### BUG-10【P1·协议】Java 按键监听永远收不到事件

> **状态:❌ 未修复**(api/espdislink/ 目录在第二轮修复中完全未改动。)

**位置**:固件 [button.cpp:204,210](src/hardware/button.cpp#L204-L210) vs Java [EspDisLink.java:95-96](api/espdislink/EspDisLink.java#L95-L96)

**现状对比**:
```cpp
// 固件发送:
client.print("KEY_PRESS:" + String(buttons[i].label) + "\n");   // e.g. "KEY_PRESS:LEFT\n"
client.print("KEY_STOP:"   + String(buttons[i].label) + "\n");
```
```java
// Java 解析:
if (msg.startsWith("KEY:")) {
    String key = msg.substring(4);     // 期望 "KEY:<name>"
```
`"KEY_PRESS:LEFT"` 不以 `"KEY:"` 开头(P ≠ :)→ **所有按键事件被静默丢弃**;即使前缀对上,`substring(4)` 也会切出 "RESS:LEFT"。另外 Java 侧按 read() 块直接转字符串,没有按 `\n` 分行,TCP 粘包/半包下还会截断拼接错误。

**修复方案**(Java 侧为主,固件不动):

1. [EspDisLink.java:30-32](api/espdislink/EspDisLink.java#L30-L32) 接口扩展:
```java
public interface ButtonListener {
    void onButtonPressed(String buttonName);
    default void onButtonReleased(String buttonName) {}   // 新增:松开事件
}
```
2. [EspDisLink.java:84-108](api/espdislink/EspDisLink.java#L84-L108) 监听线程体重写(按行缓冲 + 双前缀):
```java
keyListenerThread = new Thread(() -> {
    byte[] buffer = new byte[256];
    StringBuilder lineBuf = new StringBuilder();
    try {
        System.out.println("[ESP32-1602] 正在监听按键...");
        while (keyListenerRunning.get()) {
            int len = in.read(buffer);
            if (len <= 0) break;

            lineBuf.append(new String(buffer, 0, len,
                    java.nio.charset.StandardCharsets.UTF_8));
            int nl;
            while ((nl = lineBuf.indexOf("\n")) >= 0) {
                String msg = lineBuf.substring(0, nl).trim();
                lineBuf.delete(0, nl + 1);
                if (msg.startsWith("KEY_PRESS:")) {
                    ButtonListener l = buttonListener;
                    if (l != null) l.onButtonPressed(msg.substring(10));
                } else if (msg.startsWith("KEY_STOP:")) {
                    ButtonListener l = buttonListener;
                    if (l != null) l.onButtonReleased(msg.substring(9));
                }
            }
        }
    } catch (IOException ignored) {
    } finally {
        keyListenerRunning.set(false);
    }
}, "esp32-1602-key-listener");
```
3. (可选,若希望统一协议)固件侧把 button.cpp:204/210 的前缀改为 `KEY:PRESS:<name>` / `KEY:STOP:<name>`,Java 侧对应解析——二选一,不要两边都改一半。

**验证**:ExampleMain 里注册 listener,设备上按 LEFT/CENTER,上位机控制台应打印按下/松开事件。

---

### BUG-14【P1】蜂鸣器音量只有设计值的 ~1/4(ledcWriteTone 10-bit 陷阱)

> **状态:✅ 已修复**(第二轮确认:新增 `volumeToDutyCycle10bit()`(buzzer.cpp:35),四处调用点(buzzer.cpp:50、186、209、272,即 toneBlocking、MELODY×2、buzzerTone)全部替换。遗留:`volumeToDutyCycle`(8-bit 版,buzzer.cpp:19、29-33)已无调用者,成死代码 → BUG-39。)

**位置**:[buzzer.cpp:44-45](src/hardware/buzzer.cpp#L44-L45) 等四处(修复前行号)

**根因**(已核对 arduino-esp32 2.0.17 `esp32-hal-ledc.c` 源码):`ledcWriteTone` 内部会把该通道的 timer 重配为 **10-bit** 分辨率并更新 `channels_resolution[chan]=10`。随后按 8-bit 量程写 duty → 实际占空只有预期的 1/4。

**修复方案**(已实施):新增 10-bit 版映射函数并替换全部四处调用。

**验证**:音量 50 时示波器测 BUZZER_PIN(GPIO13)占空比应≈50%;听感音量明显变大且 0/50/100 梯度正常。

---

### BUG-15【P1】状态栏时间 +8h 双重叠加

> **状态:⚠️ 部分修复——模型方向正确,但存在关键遗漏,已由 BUG-34 记录回归**
> 第二轮确认:time_manager.cpp:26-27 增加了 `setenv("TZ","CST-8"); tzset();`,status_bar_renderer.cpp:84 删除了手动 +8,方向完全正确(系统时间保持 UTC,显示层统一由 TZ 负责)。
> **但 time_manager.cpp:129 的 `configTime(0, 0, ...)` 在 arduino-esp32 2.0.17 里会调用 `setTimeZone(0, 0)` → `setenv("TZ", "UTC0DST0", 1)`,把 initTime 设置的 "CST-8" 覆写掉**——WiFi 连上、NTP 配置完成的那一刻起,所有 localtime_r/getLocalTime(状态栏两个分支、时钟应用)都显示 UTC,即**慢 8 小时**。详见第四节 BUG-34。

**位置**:[status_bar_renderer.cpp:82-93](src/menu/status_bar_renderer.cpp#L82-L93)(修复前行号)

**根因**:两套时区机制并存,特定路径(深睡唤醒 → NTP 进行中 → 断网 → IDLE)双重叠加。

**修复方案**(统一时区模型,大部分已实施):
1. ~~configTime 偏移改 0~~(已做,但需按 BUG-34 改成 `configTzTime("CST-8", ...)`);
2. initTime 开头统一设置 TZ(已做);
3. 状态栏删手动偏移(已做);
4. 回归重点:深睡唤醒 → 断网 → 状态栏时间;NTP 成功路径时间;时钟应用显示。

---

### BUG-16【P2】深睡提示音被截断

> **状态:⚠️ 已修但有竞态——等待循环在多数情况下根本不会执行,详见第四节 BUG-35**
> 第二轮确认:button.cpp:155-158 已改为 `for (int i = 0; i < 20 && buzzerIsBusy(); ++i) vTaskDelay(50);`,但 `buzzerBusy` 要等蜂鸣器任务**出队之后**(buzzer.cpp:79)才置 true,而扫描任务入队后立即做第一次判断——此时几乎必然还是 false,循环体一次都不跑。

**位置**:[button.cpp:154-156](src/hardware/button.cpp#L154-L156)(修复前行号)

**原现状**:WARNING 音效 3×(100ms 发声+100ms 间隔)≈ 600ms,但只等 120ms 就 `enterDeepSleep()`。

**修复方案**:等待音效播完(已实施,但需按 BUG-35 补 30ms 预延迟或在入队时置 busy)。

---

### BUG-17【P2】CENTER 退出应用不弹历史栈 —— "返回"要多按一次

> **状态:✅ 已修复**(第二轮确认并复核了整条栈逻辑:menu.cpp:100-111 `exitAppInterface` 现在带守卫弹栈并恢复光标。压栈点有两处且互不重叠——`setCurrentInterface`(:72-78,进应用时)和 `_activateCurrentMenuItem`(:454-455,进子菜单时),应用激活不改 currentMenu 所以不会双重压栈;菜单内"Return"项经 restoredFromHistory 分支(:442-452)裁剪栈。CENTER 退出与电源键返回路径现已一致,无重复弹栈、无下溢(有 `s_menuHistoryDepth > 0` 守卫)。)

**位置**:[menu.cpp:104-110](src/menu/menu.cpp#L104-L110)(修复前行号)

**根因**:进应用时 `setCurrentInterface` 把当前菜单上下文压栈;CENTER 退出的 `clearCurrentInterface` 不弹栈。

**修复方案**(已实施):exitAppInterface 弹栈恢复(代码见第一轮原文)。

---

### BUG-9【P2】覆盖层备份不支持嵌套

> **状态:❌ 未修复**(第二轮确认:s_overlayBackupFrame / s_overlayBackupValid 仍为单层变量,lcd_driver.cpp:533-556。)

**位置**:[lcd_driver.cpp:500-516](src/hardware/lcd_driver.cpp#L500-L516)(修复前行号;现位于 533-556)

**场景**:番茄钟里按住 RIGHT(跳过进度条,_menuTask push)+ 同时长按电源(scanButtonsTask push)→ 第二次 push 覆盖第一次的备份 → 两次 pop 都恢复同一份 → 原画面丢失。

**修复方案**(两层深度足够,超出时拒绝):
```cpp
static LcdFrameState s_overlayBackupFrames[2];   // 替换原 s_overlayBackupFrame
static int s_overlayBackupCursorArr[2];
static int s_overlayBackupDepth = 0;             // 替换 s_overlayBackupValid

void lcdPushOverlayFrame() {
    if (s_overlayBackupDepth >= 2) {             // 嵌套超限,拒绝并告警
        LOG_LCD_WARN("Overlay depth exceeded, push ignored");
        return;
    }
    _lcdLock();                                   // 配合已落地的互斥方案
    std::memcpy(&s_overlayBackupFrames[s_overlayBackupDepth], &s_pendingFrame, sizeof(LcdFrameState));
    s_overlayBackupCursorArr[s_overlayBackupDepth] = lcdCursor;
    ++s_overlayBackupDepth;
    _lcdUnlock();
}

void lcdPopOverlayFrame() {
    _lcdLock();                                   // 同时修复 BUG-38 的锁外检查
    if (s_overlayBackupDepth <= 0) { _lcdUnlock(); return; }
    --s_overlayBackupDepth;
    const LcdFrameState& f = s_overlayBackupFrames[s_overlayBackupDepth];
    _lcdRenderDiffUnlocked(f.ddram, f.cgram, f.cgramUsed);   // 已持锁,调内部版
    lcdCursor = s_overlayBackupCursorArr[s_overlayBackupDepth];
    std::memcpy(&s_pendingFrame, &f, sizeof(LcdFrameState));
    _lcdUnlock();
}
```

---

### BUG-11【P2】Java 去重缓存跨重连不清空

> **状态:❌ 未修复**

**位置**:[EspDisLink.java:24](api/espdislink/EspDisLink.java#L24)、[121-130](api/espdislink/EspDisLink.java#L121-L130)

**场景**:连接断开重连后,设备端 `s_lastDisplayPacket` 已清空(network.cpp `_cleanupClientStreamState`),但 Java 的 `lastSentPacket` 仍保留 → 上位机重发同内容帧被本地去重吞掉 → 设备屏幕停留在旧画面。

**修复方案**:[EspDisLink.java:46-48](api/espdislink/EspDisLink.java#L46-L48) `connect(int soTimeoutMs)` 成功后:
```java
public void connect(int soTimeoutMs) throws IOException {
    transport.connect(soTimeoutMs);
    synchronized (sendLock) {
        lastSentPacket = null;   // 重连后重置去重缓存
    }
}
```

---

### BUG-18【P2】getLastErrorString 忽略入参

> **状态:✅ 已修复**(第二轮确认:config_manager.cpp:211 已改为 `switch (error)`。)

**位置**:[config_manager.cpp:210-211](src/services/config_manager.cpp#L210-L211)

**修复方案**:`switch (lastError)` → `switch (error)`(已实施)。

---

### BUG-24【P2】buzzerPlayBackSound 阻塞调用者且绕过队列

> **状态:✅ 已修复**(第二轮确认:buzzer.h:127 枚举新增 `BACK`;buzzer.cpp:129-131 processQueueItem 新增分支;buzzerPlayBackSound(:459-466)改为标准 enqueue 模式。)

**位置**:[buzzer.cpp:451-456](src/hardware/buzzer.cpp#L451-L456)(修复前行号)

**修复方案**:入队专用短音类型(已实施)。

---

### BUG-8【P3】WiFiServer 生命周期跨任务无锁

> **状态:❌ 未修复**(第二轮确认:menu.cpp:170 的 `server.begin()` 仍在。可选优化项。)

**位置**:[menu.cpp:161](src/menu/menu.cpp#L161)(修复前行号;现 170)vs [main.cpp:288-295](src/main.cpp#L288-L295)

**已核实 2.0.17 行为**:`WiFiServer::begin()` 有 `if(_listening) return;` 防重入;`end()` 对未启动的 server 是 `lwip_close(-1)`,无害。**当前无实际崩溃路径**。
**修复方案**(理顺,非紧急):删除 menu.cpp:170 的 `server.begin();` 一行(loop 的 tcpServerReady 逻辑在进入无线屏后 120ms 内就会 begin);长期看把 server 的 begin/end 也纳入 clientMutex 或统一由 loopTask 管理。

---

### BUG-19【P3】按键循环上限 5 > 实际 4

> **状态:✅ 已修复**(第二轮确认:menu.cpp:216 已改为 `i < 4`;buttons[] 确为 4 项(SIDE/LEFT/RIGHT/CENTER,button.cpp:5-10),button.h 枚举 SIDE=0/LEFT=1/RIGHT=2/CENTER=3 与数组下标一致。建议进一步用 `buttonCount` 替代硬编码 → BUG-39。)

**位置**:[menu.cpp:207](src/menu/menu.cpp#L207)(修复前行号)

**修复方案**:改为 `i < buttonCount`(已实施为硬编码 4,等效)。

### BUG-20【P3】ADC 原始值 -1 未过滤

> **状态:✅ 已修复**(随 BUG-4 改用 analogReadMilliVolts,无负值路径。)

### BUG-21【P3】About 页信息全部过时

> **状态:✅ 已修复**(第二轮确认:about.cpp 已改为 N16R8 16MB / Serial CLI / Diff 80+ FPS / AA55 TCP / 3-level PM 等真实信息。)

### BUG-22【P3】icons.h 声明与实现不匹配

> **状态:❌ 未修复**(icons.h / icons.cpp 均未改动。)

**位置**:[include/ui/icons.h:9-11](include/ui/icons.h#L9-L11) 声明 `batteryFullIcon/batteryHalfIcon/batteryLowIcon`(icons.cpp 无定义);[icons.h:35-54](include/ui/icons.h#L35-L54) 声明 `sunnyLeft[8]` 等(icons.cpp 实际名为 `sunnyLeftIcon[]`)。
**修复方案**:删除 icons.h 的 battery*Icon 三行;WeatherIcons 一组 extern 改名与 cpp 一致,或整组天气/风向图标随死代码一起删(见 BUG-25)。

### BUG-23【P3】lcdCreateChar 不判空

> **状态:✅ 已修复**(第二轮确认:lcd_driver.cpp:393 `if (slot < 0 || slot > 7 || data == nullptr) return;`;lcdCreateCharAuto:400 也加了判空返回 -1。)

### BUG-25【P3】死代码清理清单

> **状态:❌ 未修复**(wifi_config_manager.*、menuReturnToCurrentSubMenu、isReadyToDisplay、WindIcons/WeatherIcons、logger.h 旧模块枚举、memory_utils.cpp 均在。)

- src/services/wifi_config_manager.cpp + include/services/wifi_config_manager.h:全文件零实例化;与实际使用的 serial_wifi(文本格式 /wifi_config.txt)路径不同,留着误导后人。建议删除。
- menu.cpp `menuReturnToCurrentSubMenu`(:373-385)、`isReadyToDisplay`(:47):无调用者。
- icons.cpp WindIcons / WeatherIcons 全部:大创版已移除天气功能。
- logger.h 中 WEATHER/JWT/WEB/ALS 模块枚举与宏、memory_utils.cpp(零调用)。
- 建议原则:大创版目标是精简,删了能减固件体积和审查负担;若想保留备用,至少在文件头注明"未接线,保留自原项目"。

### BUG-26【P3】串口配网命令行健壮性

> **状态:❌ 未修复**

**位置**:serial_wifi.cpp:79-84、109。
**修复方案**:
- 超长(>128)时置一个 `discarding` 标志,丢弃后续字符直到行结束符;
- `wifi set` 解析:SSID/密码含空格无法配置——文档注明限制,或改用 indexOf 找第一个空格后整体作为密码;
- `wifi show` 明文打印密码,建议加掩码或注明仅调试用。

### BUG-27【P3】深睡前背光渐暗白等 2.3 秒

> **状态:✅ 已修复**(第二轮确认:sleep_manager.cpp:75-79 改为 `for (int i = brightness; i > 0; i -= 10)`,按实际亮度递减,最多 26 次。)

### BUG-28【P3】batteryAdcIsCharging 依赖陈旧缓存

> **状态:✅ 已修复,但有新副作用**(第二轮确认:battery_adc.cpp:53 现在先调用 `batteryAdcReadVoltageMv()` 刷新。⚠️ 该刷新在 ADC2 读取失败时会把 0 写入 s_lastVoltageMv 并返回 0——毒化缓存,见 BUG-36。)

### BUG-29【P3】processIncoming 声明/定义签名不一致

> **状态:✅ 已修复**(第二轮确认:protocol.cpp:12 已改为 `size_t fullLen`,与 protocol.h:26 的 `size_t len` 一致。)

### BUG-31【P3】数据帧长度校验语义

> **状态:✅ 已修复**(第二轮确认:protocol.cpp:30 已改为 `if (fullLen < 6)`,拒绝空数据帧。)

### BUG-32【P3】时钟应用未同步即被踢出

> **状态:❌ 未修复**

**位置**:clock.cpp:46-49。
**修复方案**(可选 UX 优化):未同步时停留 2-3 秒显示 "Syncing..." 并调用 `ensureTimeSyncTaskRunning()` 等待,再决定显示或退出。

### BUG-12【P3·Java】TcpTransport send/close 竞态

> **状态:❌ 未修复**

**位置**:[TcpTransport.java:58-69](api/espdislink/TcpTransport.java#L58-L69)。
**修复方案**:把连接检查移入 out 同步块:
```java
public void send(byte[] data) throws IOException {
    Objects.requireNonNull(data, "data");
    synchronized (this) {
        if (!isConnected()) throw new IOException("未连接");
        synchronized (out) {
            out.write(data);
            out.flush();
        }
    }
}
```

### BUG-13【P3·Java】文本宽度与设备不一致

> **状态:❌ 未修复**

**位置**:[LcdRenderer.java:24-40](api/espdislink/LcdRenderer.java#L24-L40) `padOrTrim` 用 `String.length()`。
**修复方案**:按"码点数"补齐:`s.codePointCount(0, s.length())` 与 `offsetByCodePoints` 截断,避免 emoji(代理对)造成行宽不齐。仅影响含 emoji 文本,优先级最低。

### BUG-33【P3】FastLED.show() 并发

> **状态:✅ 已修复**(第二轮确认:rgb_led.cpp:9-26 updateColor/updateBrightness 只改 `currentColor/currentBrightness` 状态,删除了立即 `FastLED.show()`;_rgbTask(:29-43)每 200ms 轮询,状态有变化时统一 `setBrightness + leds[0] + show()`。方案完全符合第一轮建议。)

---

## 四、第二轮审查新增问题(BUG-34~40)

> 以下问题全部在用户第一轮修复**之后**的当前代码上确认,行号为当前代码行号。

### BUG-34【P1·回归】configTime(0,0) 会把 TZ 覆写为 UTC —— BUG-15 修复不完整,NTP 之后时间显示慢 8 小时

> **状态:✅ 已修复**(第三轮确认:time_manager.cpp:129 已改为 `configTzTime("CST-8", "ntp.aliyun.com", ...)`,initTime 的 setenv 兜底保留。与建议方案完全一致。)

**位置**:[src/services/time_manager.cpp:129](src/services/time_manager.cpp#L129)

**现状代码**:
```cpp
// 配置NTP服务器，系统时间保持 UTC，显示层由 TZ 统一负责 +8
configTime(0, 0, "ntp.aliyun.com", "ntp1.aliyun.com", "ntp.ntsc.ac.cn");
```

**根因**(已对照 arduino-esp32 2.0.17 `cores/esp32/esp32-hal-time.c` 确认):
```c
void configTime(long gmtOffset_sec, int daylightOffset_sec, const char* server1, ...)
{
    ...
    sntp_init();
    setTimeZone(-gmtOffset_sec, daylightOffset_sec);   // ← configTime 最后会设置 TZ!
}

static void setTimeZone(long offset, int daylight)
{
    char cst[17] = {0};
    ...
    sprintf(cst, "UTC%ld", offset / 3600);      // offset=0 → "UTC0"
    ...
    sprintf(cdt, "DST%ld", tz_dst / 3600);      // daylight=0 → "DST0"
    sprintf(tz, "%s%s", cst, cdt);              // "UTC0DST0"
    setenv("TZ", tz, 1);                        // ← 覆写 TZ!
    tzset();
}
```
即 **`configTime(0,0,...)` 并不是"不动时区",它会主动把 TZ 环境变量覆写成 `"UTC0DST0"`**,把 initTime(time_manager.cpp:26-27)设置的 `"CST-8"` 干掉。而 `configTzTime(const char* tz, ...)`(同一头文件提供)才是"按字符串设置 TZ"的版本:
```c
void configTzTime(const char* tz, const char* server1, ...)
{
    ...
    sntp_init();
    setenv("TZ", tz, 1);
    tzset();
}
```

**触发链**(必现):WiFi 连接成功 → timeSyncTask → `initNtpTimeSync()` → configTime → TZ 变 "UTC0DST0" → 之后所有 `localtime_r` / `getLocalTime` 都按 UTC 解析:
- 状态栏 SUCCESS 分支(status_bar_renderer.cpp:77,用 `localTimeInfo`)→ 慢 8 小时;
- 状态栏 RTC 分支(status_bar_renderer.cpp:84)→ 慢 8 小时;
- 时钟应用(clock.cpp 的 getLocalTime)→ 慢 8 小时;
- 同步成功的日志(time_manager.cpp:168 的 strftime)→ 慢 8 小时。

也就是说:BUG-15 的修复把原来"罕见路径 +16h"的问题,换成了"NTP 配置后常态 -8h"。系统时间本身(epoch)是对的,坏的只是显示层。

**修复**(一行,改用 configTzTime):
```cpp
// time_manager.cpp:129 替换为:
configTzTime("CST-8", "ntp.aliyun.com", "ntp1.aliyun.com", "ntp.ntsc.ac.cn");
```
initTime 里的 `setenv("TZ", "CST-8", 1); tzset();`(time_manager.cpp:26-27)**保留**——它是深睡唤醒后未连 WiFi 阶段的兜底。

**验证**:NTP 同步成功后状态栏时间与本机一致;进入时钟应用时间正确;断网(WiFi 掉线 → IDLE)后状态栏时间依旧正确。

---

### BUG-35【P2·回归】深睡提示音等待循环存在竞态,多数情况下直接被跳过 —— BUG-16 修复形同虚设

> **状态:✅ 已修复**(第三轮确认:两条建议都做了——enqueueSound 入队成功即置 `buzzerBusy = true`(buzzer.cpp:62);button.cpp:156 入队后先 `vTaskDelay(30ms)` 再进等待循环。**遗留一个 μs 级残余窗口**:processQueueItem 在处理完上一个音效的尾部置 `buzzerBusy = false`,与下一条出队之间存在微小间隙,等待循环理论上可能提前退出——见 BUG-42 的一行加固。)

**位置**:[src/hardware/button.cpp:154-158](src/hardware/button.cpp#L154-L158);关联 [src/hardware/buzzer.cpp:79](src/hardware/buzzer.cpp#L79)、[buzzer.cpp:219](src/hardware/buzzer.cpp#L219)、[buzzer.cpp:227](src/hardware/buzzer.cpp#L227)

**现状代码**:
```cpp
buzzerPlaySleepSound();
// 等待提示音播完（WARNING 全长约 600ms），避免深睡截断
for (int i = 0; i < 20 && buzzerIsBusy(); ++i) {
    vTaskDelay(pdMS_TO_TICKS(50));
}
enterDeepSleep();
```

**根因**:`buzzerBusy` 只在蜂鸣器任务**出队之后**才置位:
```cpp
// buzzer.cpp:227 —— 任务阻塞等队列
if (xQueueReceive(buzzerQueue, &item, portMAX_DELAY) == pdTRUE) {
    processQueueItem(item);      // buzzer.cpp:79 才 buzzerBusy = true
}
```
而 scanButtonsTask 调用 `buzzerPlaySleepSound()`(只是 xQueueSend 入队,buzzer.cpp:55-70)**立即**执行第一次 `buzzerIsBusy()` 判断。两个任务同为优先级 1(scan task 固定核 0,button.cpp:237-240;buzzer task 未绑核,优先级 1,buzzer.cpp:250-257):xQueueSend 只是唤醒 buzzer 任务,scan 任务自己不买账继续跑到判断处——此刻 buzzer 任务根本没机会跑,buzzerBusy 几乎必然还是 false → **循环体一次都不执行 → 直接 enterDeepSleep**,和修复前一样截断提示音。

**修复**(最小改动,两处任选其一,建议都做):

1. button.cpp:155,入队后先让出一拍再进入等待循环:
```cpp
buzzerPlaySleepSound();
vTaskDelay(pdMS_TO_TICKS(30));   // 给蜂鸣器任务出队置位的时间
for (int i = 0; i < 20 && buzzerIsBusy(); ++i) {
    vTaskDelay(pdMS_TO_TICKS(50));
}
enterDeepSleep();
```
2. buzzer.cpp `enqueueSound`(:55-70),xQueueSend 成功后置位(入队即视为占用;processQueueItem 里的置位保留,无害):
```cpp
    if (xQueueSend(buzzerQueue, &item, 0) != pdTRUE) {
        return false;  // 队列满
    }
    buzzerBusy = true;   // 入队即占用,避免"刚入队还没出队"窗口内 busy==false
    return true;
```

**验证**:长按电源键触发深睡,WARNING 三声完整播完(~600ms)后才灭屏进入深睡。

---

### BUG-36【P2】ADC2 读取失败时 analogReadMilliVolts 返回 0,会毒化电压缓存与状态栏(BUG-4 修复的副作用)

> **状态:✅ 已修复**(第三轮确认:battery_adc.cpp:28-37 加了 `pinMv == 0 → continue` 过滤 + `valid == 0 → return s_lastVoltageMv` 回退,缓存不再被毒化;status_bar_renderer.cpp:180-181 新增 `else if (voltage == 0) lcdPrint("--  ")` 分支,4 列宽度与 DC 分支对齐。`!s_initialized` 时也改为返回上次有效值。与建议方案一致。剩余风险:ADC2 与 WiFi 争用的实际失败率需上板实测,硬件层建议见原方案第 3 点。)

**位置**:[src/hardware/battery_adc.cpp:22-39](src/hardware/battery_adc.cpp#L22-L39);连带 status_bar_renderer.cpp:121-127、170、185-189

**现状代码**:
```cpp
const int samples = 8;
uint32_t mvSum = 0;
int valid = 0;
for (int i = 0; i < samples; i++) {
    uint32_t pinMv = analogReadMilliVolts(BATTERY_ADC_PIN);
    mvSum += pinMv;          // ← 失败时的 0 也被累加
    valid++;
}
...
uint32_t batMv = (uint32_t)((mvSum / valid) * BATTERY_DIVIDER_RATIO);
s_lastVoltageMv = batMv;     // ← 0 被写入缓存
```

**根因**(已对照 arduino-esp32 2.0.17 `cores/esp32/esp32-hal-adc.c` 确认):
```c
uint16_t __analogReadRaw(uint8_t pin)
{
    ...
    if(channel > (SOC_ADC_MAX_CHANNEL_NUM - 1)){        // ADC2 通道
        r = adc2_get_raw( channel, __analogWidth, &value);
        if ( r == ESP_OK ) {
            return mapResolution(value);
        } else if ( r == ESP_ERR_TIMEOUT ) {
            log_e("GPIO%u: %s: ADC2 is in use by Wi-Fi. ...", ...);   // ← WiFi 争用
        }
        ...
    }
    ...
    return value;    // ← 失败时 value 保持 0
}
// __analogReadMilliVolts:esp_adc_cal_raw_to_voltage(0, &chars) == 0
```
即 **ADC2 读取失败(ESP_ERR_TIMEOUT,WiFi 正在用 ADC2)时 `analogReadMilliVolts()` 不报错,直接返回 0**。GPIO14 在 ESP32-S3 上是 ADC2_CH3,而 WiFi 开启(推流是本项目主场景)恰恰是 ADC2 争用高发期。

**失败链条**:
1. `analogReadMilliVolts(14)` → 0 → 8 次平均仍 0 → `batteryAdcReadVoltageMv()` 把 `s_lastVoltageMv` 写成 0 并返回 0;
2. status_bar_renderer.cpp:121-127 每 10s 的缓存刷新把 `s_cachedBatteryVoltage_mV` 写成 0 → :170 `>= 2500` 不成立 → :185-189 走 else 分支**显示 "DC"**(设备明明用电池,误导);
3. `batteryAdcIsCharging()`(battery_adc.cpp:53,BUG-28 修复后的刷新)自己也把缓存毒化成 0,充电判断恒 false;
4. `batteryAdcReadPercent()` 返回 0%。

**修复**:

1. battery_adc.cpp:22-39,失败样本过滤 + 全失败时保留上次有效值(顺带删掉无意义的 `valid` 计数简化逻辑):
```cpp
uint32_t batteryAdcReadVoltageMv() {
    if (!s_initialized) return 0;

    const int samples = 8;
    uint32_t mvSum = 0;
    int valid = 0;
    for (int i = 0; i < samples; i++) {
        uint32_t pinMv = analogReadMilliVolts(BATTERY_ADC_PIN);
        if (pinMv == 0) continue;        // ADC2 与 WiFi 争用失败,丢弃本次
        mvSum += pinMv;
        valid++;
    }
    if (valid == 0) {
        return s_lastVoltageMv;          // 全部失败:返回上次有效值,不毒化缓存
    }

    uint32_t batMv = (uint32_t)((mvSum / valid) * BATTERY_DIVIDER_RATIO);
    s_lastVoltageMv = batMv;
    s_lastReadMs = millis();
    return batMv;
}
```
2. status_bar_renderer.cpp:185-189,区分"读数失败"和"DC 供电"(即 BUG-1 修复建议第 4 点,当时未实施):
```cpp
} else if (s_cachedBatteryVoltage_mV == 0) {
    lcdPrint("--  ");   // 读取失败/尚未读到
} else {
    lcdCreateCharAuto(iconsGet("dc_left"));
    lcdCreateCharAuto(iconsGet("dc_right"));
    lcdPrint("DC  ");
}
```
3. 上板实测 ESP32-S3(IDF 4.4 legacy ADC 驱动 + WiFi)下 GPIO14 的实际读数稳定性;若失败率高,这是硬件布线约束(ADC1 引脚 GPIO1~10 已被 LCD/RGB/按键占满),**下一版 PCB 把分压挪到空闲 ADC1 引脚**。
4. (可选)推流高负载期间降低状态栏电池刷新频率,减少 ADC2 争用次数。

**验证**:推流中状态栏电量不再跳成 0%/"DC";断开 WiFi 后读数恢复;串口偶见 "ADC2 is in use by Wi-Fi" 日志但 UI 数值平稳。

---

### BUG-37【P3】lcdCreateChar 仍是唯一未加锁的公开写路径(BUG-6 修复残留)

> **状态:✅ 已修复**(第三轮确认:lcd_driver.cpp:393-397 函数体已用 `_lcdLock/_lcdUnlock` 包裹。至此 LCD 驱动全部公开写路径都在锁内。)

**位置**:[src/hardware/lcd_driver.cpp:392-396](src/hardware/lcd_driver.cpp#L392-L396);调用方 [src/hardware/button.cpp:38](src/hardware/button.cpp#L38)(_renderSleepProgress,scanButtonsTask 上下文)、[src/ui/hold_progress.cpp:16](src/ui/hold_progress.cpp#L16)(_menuTask 上下文)

**现状代码**:
```cpp
void lcdCreateChar(int slot, const uint8_t data[8]){
    if (slot < 0 || slot > 7 || data == nullptr) return;

    std::memcpy(s_pendingFrame.cgram[slot], data, 8);   // ← 不持 s_lcdMutex
}
```

**风险**:若此刻 loopTask 正持锁在 `_lcdRenderDiffUnlocked` 里读 cgram 写硬件 → 撕裂写(CGRAM 半新半旧)。实际窗口很窄(覆盖层激活时 loopTask 通常被 powerKeyOverlayActive 挡住),但它是互斥方案里唯一漏掉的公开写入口,堵上才算闭环。

**修复**:
```cpp
void lcdCreateChar(int slot, const uint8_t data[8]){
    if (slot < 0 || slot > 7 || data == nullptr) return;
    _lcdLock();
    std::memcpy(s_pendingFrame.cgram[slot], data, 8);
    _lcdUnlock();
}
```
(函数无嵌套调用,整函数加锁无死锁风险;lcdCreateCharAuto 内部已有自己的锁,不受影响。)

---

### BUG-38【P3】lcdPopOverlayFrame 的 valid 检查在锁外 —— TOCTOU(BUG-6 修复残留)

> **状态:✅ 已修复**(第三轮确认:lcd_driver.cpp:547-556 `_lcdLock()` 已提前到检查之前,检查失败时在锁内 `_lcdUnlock()` 后返回。与建议方案一致。)

**位置**:[src/hardware/lcd_driver.cpp:546-556](src/hardware/lcd_driver.cpp#L546-L556)

**现状代码**:
```cpp
void lcdPopOverlayFrame() {
    if (!s_overlayBackupValid) {    // ← 锁外检查
        return;
    }
    _lcdLock();
    _lcdRenderDiffUnlocked(...);
    ...
}
```

**后果**:两个任务(如 scanButtonsTask 松开电源键 + _menuTask 结束进度条)同时通过锁外检查 → 先后两次都进入临界区,第二次把同一份备份再恢复一遍(本应失败返回)。轻则重复写屏,重则与 BUG-9 的单层备份问题叠加造成状态错乱。

**修复**:把检查挪进锁内:
```cpp
void lcdPopOverlayFrame() {
    _lcdLock();
    if (!s_overlayBackupValid) {
        _lcdUnlock();
        return;
    }
    _lcdRenderDiffUnlocked(s_overlayBackupFrame.ddram, s_overlayBackupFrame.cgram, s_overlayBackupFrame.cgramUsed);
    lcdCursor = s_overlayBackupCursor;
    std::memcpy(&s_pendingFrame, &s_overlayBackupFrame, sizeof(LcdFrameState));
    s_overlayBackupValid = false;
    _lcdUnlock();
}
```

---

### BUG-39【P3·清理】第二轮修复遗留的清理项

> **状态:✅ 已修复**(第三轮确认:①buzzer.cpp 8-bit 版 `volumeToDutyCycle` 已删除,前置声明同步更新为 10bit 版;②status_bar_renderer.cpp `s_cachedCurrentBattery_mA` 字段及三处赋值已删;③menu.cpp:216 已改用 `buttonCount`(经 menu.h → button.h 可见,编译无问题);④mydefine.h `DC_PLUG_PIN` 已删、`LCD_CTL` 注释已改为"LEDC PWM 输出"。**剩余两项转入 BUG-43**:GMT_OFFSET_HOUR 成死宏、version.txt 仍未 git add。)

1. **buzzer.cpp:19、29-33** `volumeToDutyCycle`(8-bit 版)已无任何调用者——删除,或保留但加注释"仅 ledcSetup(8-bit) 路径可用,ledcWriteTone 后必须用 10bit 版",防止未来误用。
2. **battery_adc.cpp:27、31、33** `valid` 计数永远等于 samples,纯摆设——按 BUG-36 改造后自然消失。
3. **status_bar_renderer.cpp:9、104、123** `s_cachedCurrentBattery_mA` 只写不读(充电判断已改用 batteryAdcIsCharging)——删除该字段及三处赋值。
4. **menu.cpp:216** `for (int i = 0; i < 4; i++)`——当前正确(buttons[] 恰 4 项),但 button.h:53 已有 `extern const int buttonCount`,建议改用 `i < buttonCount`,未来加按键不再错位。
5. **version.txt 未入库**:git status 显示 `?? version.txt`——执行 `git add version.txt` 并提交,否则其他人克隆仍会落入兜底版本号("0.0.0-dev")。
6. **BUG-4 的附带清理仍未做**:
   - mydefine.h:103 `DC_PLUG_PIN 14`——与电池 ADC 同脚、全项目无引用,删除以免误导;
   - mydefine.h:61 `LCD_CTL 18` 注释"对比度控制引脚(ADC)"——实际是 LEDC PWM 输出,改注释。

---

### BUG-40【P3·补录】番茄钟绕过去抖直接读按键,且有长阻塞(第一轮发现但漏了编号,此轮补录)

> **状态:❌ 未修复**(BUGFIX_REPORT.md 第四节确认:需重构为非阻塞状态机,暂缓。pomodoro.cpp:115/:100/:52/:56 维持原状。)

**位置**:[src/applications/pomodoro.cpp:115](src/applications/pomodoro.cpp#L115)、[:100](src/applications/pomodoro.cpp#L100)、[:52,56](src/applications/pomodoro.cpp#L52-L56)

**问题**:
1. :115 `const bool rightState = (digitalRead(BUTTON_RIGHT_PIN) == HIGH);` —— 绕过扫描任务的去抖状态直接读裸电平,机械抖动会让"按住 RIGHT 跳过"逻辑抖动触发。应改读 `currentButtonState[RIGHT]`(扫描任务维护的去抖后状态,button.cpp:16)。
2. :100 `buttonJustPressed[CENTER]` 直接读共享 volatile,与扫描任务跨任务竞争且消费语义混乱;应统一走 `isButtonReadyToRespond(CENTER, ...)`(现有 appHandleCenterExit 工具,menu.cpp:113-119)。
3. :52、:56 告警相位切换各 `vTaskDelay(pdMS_TO_TICKS(120))` 长循环 ≈ 1.44s,期间 _menuTask 完全阻塞——状态栏动画/时间刷新冻结。建议改非阻塞状态机(现成工具 `appShouldRunPeriodic`,menu.cpp:150)。

**说明**:属体验/健壮性优化,不阻断功能;RIGHT-hold 的数字递增等其他路径若也有 digitalRead,一并改。

---

## 五、第三轮审查新增问题(BUG-41~43)

> 以下问题在用户第二轮修复**之后**的当前代码上确认,行号为当前代码行号。

### BUG-41【P2·回归】深睡前 RGB 熄灯可能不生效 —— BUG-33 修复引入的回归

**位置**:[src/services/sleep_manager.cpp:80](src/services/sleep_manager.cpp#L80)(调用点);[src/hardware/rgb_led.cpp:21-26](src/hardware/rgb_led.cpp#L21-L26)、[:33-42](src/hardware/rgb_led.cpp#L33-L42)(根源)

**现状代码**:
```cpp
// sleep_manager.cpp(enterDeepSleep,深睡前收尾):
    for (int i = brightness; i > 0; i -= 10) {
        changeBrightness(-10);      // ← 这是 LCD 背光,同步生效
        delay(10);
    }
    updateBrightness(0);            // ← 这是 RGB 灯,BUG-33 修复后只改状态!

// rgb_led.cpp(BUG-33 修复后的 updateBrightness):
void updateBrightness(uint8_t newBrightness) {
  if (newBrightness == currentBrightness) return;
  currentBrightness = newBrightness;   // ← 不再调用 FastLED.show()
}

// rgb_led.cpp(_rgbTask,轮询间隔 200ms):
  while(1) {
    if (currentColor != lastColor || currentBrightness != lastBrightness) {
      FastLED.setBrightness(currentBrightness);
      leds[0] = currentColor;
      FastLED.show();
      ...
    }
    vTaskDelay(pdMS_TO_TICKS(200));    // ← 最坏要等 200ms 才刷新
  }
```

**根因**:BUG-33 修复把 `updateBrightness` 改成"只改状态、由 _rgbTask 统一刷新"(修复本身正确,推流路径需要)。但 `enterDeepSleep()` 里的 `updateBrightness(0)` 依赖这个副作用——它原本是**同步熄灯**。现在熄灯动作变成异步:从 `updateBrightness(0)` 到 `esp_deep_sleep_start()` 之间只有 `delay(10)` + `delay(100)` ≈ **110ms+**(电源键已松开的正常路径;若还按着会等释放,那反而是用户看着灯等),而 _rgbTask 的轮询周期是 **200ms**——最后一次轮询若发生在 `updateBrightness(0)` 之前,下一次轮询还没到系统就睡了。

**后果**:SK6812 会保持最后一次锁存的颜色和亮度(默认蓝色、亮度 128)——**深睡期间 RGB 灯保持点亮**。深睡期间 GPIO 不保持驱动、数据线浮空,SK6812 断电前锁存什么就显示什么;只有等到下次唤醒后 _rgbTask 才会把它刷掉。表现为"关机了灯还亮着",待机漏电 + 观感 bug。BUG-33 修复之前 `updateBrightness(0)` 内部直接 `FastLED.show()`,同步生效,不存在此问题。

**修复**(推荐方案 A,一行;或方案 B 更严谨):

方案 A —— 深睡路径给 _rgbTask 一拍时间(sleep_manager.cpp:80 之后插入):
```cpp
    updateBrightness(0);
    vTaskDelay(pdMS_TO_TICKS(250));   // 等 _rgbTask 的 200ms 轮询把熄灯刷出去
```

方案 B —— rgb_led.cpp 提供同步刷新接口,深睡路径调用(与 _rgbTask 共用一把锁,顺带把"谁来 show"收敛到一处):
```cpp
// rgb_led.h 新增声明
void rgbLedApplyNow();

// rgb_led.cpp 新增
static SemaphoreHandle_t s_rgbMutex = nullptr;   // initrgb() 里创建

void rgbLedApplyNow() {
    if (s_rgbMutex) xSemaphoreTake(s_rgbMutex, portMAX_DELAY);
    FastLED.setBrightness(currentBrightness);
    leds[0] = currentColor;
    FastLED.show();
    if (s_rgbMutex) xSemaphoreGive(s_rgbMutex);
}
// _rgbTask 的刷新体改调 rgbLedApplyNow(),消除重复代码
// sleep_manager.cpp:80 改为:
    updateBrightness(0);
    rgbLedApplyNow();                 // 同步熄灯,不依赖任务调度
```

**验证**:长按电源深睡,RGB 灯应随 LCD 背光一起熄灭;深睡期间灯不亮;唤醒后恢复正常。反复 10 次。

---

### BUG-42【P3】buzzerBusy 在相邻音效之间存在 μs 级 false 负窗口(BUG-35 修复的残余)

**位置**:[src/hardware/buzzer.cpp:292-294](src/hardware/buzzer.cpp#L292-L294)(buzzerIsBusy);关联 processQueueItem 尾部的 `buzzerBusy = false;`

**场景**:深睡等待循环每 50ms 查一次 `buzzerIsBusy()`。若 WARNING 之前队列里还有别的音效(如导航 CLICK),`processQueueItem` 在处理完 CLICK 的尾部置 `buzzerBusy = false`,然后回到 `xQueueReceive` 取出 WARNING 再置 true——**这中间是一个微秒级的 false 窗口**。等待循环若恰好在这个瞬间采样,会误判"播完了"而提前进入深睡,WARNING 被截断。概率极低(μs 窗口 vs 50ms 采样周期),但一行就能堵死。

**修复**:
```cpp
bool buzzerIsBusy() {
    // 播放中或队列里还有待播项,都算忙(堵住两条音效之间的 false 负窗口)
    return buzzerBusy || (buzzerQueue != nullptr && uxQueueMessagesWaiting(buzzerQueue) > 0);
}
```
(buzzer.cpp 已在 FreeRTOS 上下文,直接可用 uxQueueMessagesWaiting;buzzerTaskFunction 阻塞在 xQueueReceive 上,该查询不影响其语义。)

---

### BUG-43【P3·清理】第三轮遗留清理项

1. **mydefine.h:143 `GMT_OFFSET_HOUR` 已成死宏**——configTzTime 改造后全仓库再无引用(第三轮 grep 确认仅剩定义处)。删除,或保留并在注释注明"时区已由 TZ=CST-8 统一管理"。
2. **version.txt 仍未入库**——`git status` 仍显示 `?? version.txt`(两轮报告都提了,但还没执行)。务必 `git add version.txt` 并提交,否则"新克隆构建失败"只是被兜底掩盖,版本号永远是 0.0.0-dev。
3. **BUGFIX_REPORT.md 两处笔误**(不影响代码,建议顺手改):
   - 第四节标题"未修复清单(7 项)"与表内 10 行(BUG-10/9/11/12/13/22/25/26/32/40)不符——改"10 项"或删"7 项";
   - 第二节"已修复清单"P1 表格混入一行"BUG-10 | **未修复**",放在已修复表里容易误读——移到第四节。
4. (可选)**测试环境提醒**:test_lcd_fps/test_cgram_diff 每次 lcdRenderDiff 现在都要过互斥锁,采样含锁开销——仍远低于断言阈值,无需改动,解读数据时知悉即可。

---

## 六、观察项(非 bug,建议关注)

1. **SIDE 键 = 电源键同脚(GPIO12)**(mydefine.h):非菜单模式下短按会同时(a)发 `KEY_PRESS:SIDE` 给上位机、(b)触发返回主菜单。若是有意的双功能,建议在 README 写明;否则把 buttons[] 里的 SIDE 项移除。
2. **CPU 频率双轨制**:`_stabilizePowerManagement`(esp_pm DFS)与 `_setCpuTargetFreqMhz`(setCpuFrequencyMhz 直改)混用(main.cpp)。esp_pm 会在锁释放时按自己的策略调频,盖掉 setCpuFrequencyMhz 的设定。建议统一走 esp_pm 锁。
3. **protocol.cpp `esp_task_wdt_reset()`**:loopTask 未订阅 TWDT 时该调用静默返回 NOT_FOUND,无害;保留即可。
4. **深睡唤醒仅认 EXT0**(sleep_manager.cpp):可考虑用 `esp_reset_reason()` 把上电复位也纳入"有 RTC 时间就恢复"。
5. **深睡时等待任务退出只等 handleTask/_menuTask**(sleep_manager.cpp):其他任务有自身退出检查,风险低;BUG-6/7 修复后窗口进一步缩小。
6. **partitions.csv 末行无换行符**:功能正常,建议补上。
7. **测试环境固化**:test_lcd_fps/test_cgram_diff 两个在板测试现在每次 lcdRenderDiff 都要过一遍互斥锁,采样数据会包含锁开销(仍远低于阈值),结论解读时留意。

---

## 七、修复顺序(第三轮更新)

### 各批次执行情况

```
✅ 第 1 批(能跑):  BUG-2 → BUG-1 → BUG-3          —— 全部完成
✅ 第 2 批(硬件):   BUG-4 + BUG-20 + BUG-28        —— 完成(ADC2 风险已由 BUG-36 修复兜住)
✅ 第 3 批(并发):   BUG-6 → BUG-7 → BUG-33         —— 完成(残留已清:BUG-37/38 ✅;BUG-33 引入 BUG-41 🆕)
☑️ 第 4 批(功能):   BUG-14 → BUG-15 → BUG-16/17/18/24 —— 完成(BUG-34/35 两个回归均已修复 ✅)
⬜ 第 5 批(上位机): BUG-10 → BUG-11 → BUG-12/13    —— 未动(Java 侧 4 个全在)
⬜ 第 6 批(清理):   BUG-21/23/29/31/39 ✅;BUG-22/25/26/32 未动;BUG-40 未动
```

### 第三轮之后的建议顺序

```
第 R1 批(堵最新回归,改动极小):
  BUG-41 (深睡前 RGB 熄灯,方案 A 一行 / 方案 B 十行) + BUG-42 (buzzerIsBusy 一行) + BUG-43 (死宏删除 + git add version.txt)
  验证:长按电源深睡 → RGB 与背光同时熄灭,三声提示音完整;唤醒正常
第 R2 批(上位机联调,原第 5 批,只剩这一块硬骨头):
  BUG-10 (按键协议,Java 侧改) → BUG-11 (重连去重) → BUG-12/13
  验证:ExampleMain 注册 listener 收到按下/松开;断网重连后画面刷新正常
第 R3 批(收尾清理):
  BUG-9 (覆盖层两层) → BUG-40 (番茄钟去抖/非阻塞) → BUG-8/22/25/26/32
  验证:全功能回归一遍
```

每批修完做一次完整回归:编译 → 烧录 → 菜单导航 → 串口配网 → 连 WiFi → Java ExampleMain 推流+按键+TONE → 长按电源深睡 → 唤醒后时间正确、RGB 熄灭。
