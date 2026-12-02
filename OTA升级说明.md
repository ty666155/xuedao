# OTA 升级说明 · 车载数字仪表盘（F407 + F103）

> 工程：`D:\my project`（STM32F407ZGT6 仪表盘主控）
> 从机：`D:\my project（f103）`（STM32F103C8T6 A/B 双节点）
> 主机工具：`tools/ota_tool.py`
> 最后更新：2026-11-30（新增资源包通道 + 全链路实测，见 §6 / §12）

---

## 1. 一句话原理

**新固件不覆盖正在运行的代码，而是先写到另一块下载区；校验通过后写一条「待安装」记录，由 Bootloader 在下次开机时搬到运行区。**

下载中断电 → 老固件完好；搬运中断电 → 下次开机自动重搬（幂等）；下载区 CRC 坏了 → Bootloader 拒绝擦运行区。

在此基础上还有第二条通道：**资源/配置包**（几百字节 ~ 几 KB）走 MQTT 直接写两个资源槽，秒级完成，带自动回滚。

---

## 2. 三条升级通道

| 通道 | 用途 | 典型耗时 | 依赖 |
|---|---|---|---|
| J-Link / Keil | 开发期烧录、救砖 | ~30 秒 | J-Link |
| 串口救援（USART1） | 无 J-Link 时整包烧录 | ~35 秒 | USB-TTL（CH340） |
| MQTT（WiFi） | 资源包 / 固件整包 | 资源包秒级；固件见 §12 | ESP8266 |

系统结构：

```text
F407（仪表盘）：
  服务器/PC ──MQTT──> ESP8266 ──UART──> App(ota_net) ──> Slot B
                                              │
                                        写 PENDING / 复位
                                              ↓
                                     Bootloader 校验、搬 B→A、跳转

F103（A/B 从机）：
  PC + PCAN ──CAN 0x7A0──> App 收到 ENTER ──写 BKP──> 复位
                                              ↓
                                     Bootloader 收 INFO/DATA/END
                                              ↓
                                     Slot B ──复位──> 搬 B→A、跳转
```

---

## 3. 分区表

### 3.1 F407ZGT6（1 MB Flash，扇区不等宽）

| 区域 | 起始 | 大小 | 扇区 | 说明 |
|---|---|---|---|---|
| Bootloader | 0x08000000 | 32 KB | S0–S1 | 上电先跑，不参与升级 |
| 元数据副本 0 | 0x08008000 | 16 KB | S2 | 32 字节结构体 |
| 元数据副本 1 | 0x0800C000 | 16 KB | S3 | 与副本 0 互为备份 |
| **运行区 Slot A** | 0x08010000 | 448 KB | S4–S7 | **App 链接地址** |
| 固件下载区 | 0x08080000 | 256 KB | S8–S9 | 新固件先落这里，**镜像上限 256 KB** |
| 资源槽 A | 0x080C0000 | 128 KB | S10 | 配置/主题包 |
| 资源槽 B | 0x080E0000 | 128 KB | S11 | 另一份，交替写 |

App 实际大小 **235940 字节（0x399A4）**；距 256 KB 的下载区上限还有约 20 KB 余量。

> ⚠️ **F407 的扇区不是等宽的**：S0–S3 是 16 KB，S4 是 64 KB，S5–S11 才是 128 KB。
> 任何「按地址算扇区号」的代码都不能用 `(addr - 0x08000000) / 0x20000`，必须查表（`res_store.c` 的 `res_sector_of()`）。这一条踩过坑：算错一位就会把 Slot A 里的运行代码擦掉。

### 3.2 F103C8T6（64 KB Flash，1 KB 页）

| 区域 | 起始 | 大小 | 页 | 说明 |
|---|---|---|---|---|
| Bootloader | 0x08000000 | 8 KB | 0–7 | 必须小于 8 KB |
| 元数据副本 0 | 0x08002000 | 1 KB | 8 | 32 字节结构体 |
| 元数据副本 1 | 0x08002400 | 1 KB | 9 | 备份 |
| **运行区 Slot A** | 0x08002800 | 24 KB | 10–33 | **F103 App 链接地址** |
| **下载区 Slot B** | 0x08008800 | 24 KB | 34–57 | 新固件先落这里 |
| 保留 | 0x0800E800 | 6 KB | 58–63 | 以后扩展 |

---

## 4. 固件 OTA 的实现（F407 App 侧）

### 4.1 三个关键约定

1. **App 链接在 0x08010000，大小 0x70000**（Keil IROM1 / OCR_RVCT4）
2. **启动时 VTOR 指向 0x08010000**：`system_stm32f4xx.c` 打开 `USER_VECT_TAB_ADDRESS`、`VECT_TAB_OFFSET = 0x10000`；`main.c` 再兜底 `SCB->VTOR = OTA_SLOT_A_ADDR;`
3. Bootloader 永远在 0x08000000，**不参与升级**（保证可信起点）

### 4.2 下载流程（`ota.c` + `ota_net.c`）

```text
START <size> <crc32> <version>
   ↓  OTA_Begin()
   · 校验参数（size <= 256KB，不能踩到资源区）
   · 若上次是"接收中"且 size/crc 相同 → 取 progress 作为续传断点
   · 先擦完本次要用的下载区扇区（避免 DATA 阶段长时间阻塞）
   · 写元数据 state=RECEIVING, progress=断点
   ↓
DATA <offset> <hex>            ← 每包 128 字节，hex 编码
   ↓  OTA_Write()
   · offset 必须等于已写字节数（顺序写）
   · PVD 检查：电压 < 2.9V 直接拒绝，不再写 Flash
   · 每 16 KB 把 progress 落一次元数据（掉电续传用）
   ↓
END
   ↓  OTA_Finish()
   · 校验整个下载区 CRC32
   · 通过 → 元数据 state=PENDING
   · 失败 → state=FAILED，Slot A 一个字节都不动
   ↓ OTA_Reboot(300)
```

**为什么用 hex 而不是二进制**：ESP8266 的 AT 透传对 `0x00 / 0x0D / 0x0A` 敏感，hex 全是可打印字符，MQTT 和 UART 都不会截断。

### 4.3 掉电保护三件套

| 机制 | 位置 | 作用 |
|---|---|---|
| PVD 低压检测（2.9 V） | `OTA_EnableBrownout()` + `ota_power_low()` | 电压一跌就停写 |
| 16 KB 断点 | 元数据 `progress` | 重新 START 返回 `resume=N`，从断点继续 |
| 元数据双副本 | S2 / S3，取 `seq` 大的 | 擦写元数据时断电，至少一份有效 |

### 4.4 Bootloader 上电流程

```text
初始化 UART1(115200)
  → 读 S2/S3 两份元数据，取 seq 大的
  → 若 state=PENDING：
       校验 Slot B 的 CRC
       擦 S4–S7（运行区）
       逐字搬 B → A
       再校验 A 的 CRC
       成功才写 INSTALLED（失败保持 PENDING，下次重试）
  → App 合法？
       是：打印 "APP VALID, [R] rescue within 1.5s..."
           1.5 秒内收到 R 进救援模式，否则跳 0x08010000
       否：打印 "NO VALID APP, rescue mode"，一直等串口救援
```

产物：`Bootloader/MDK-ARM/out/Bootloader.hex`（0x08000000，5.8 KB）。

### 4.5 串口救援协议（USART1，115200 8N1）

没有 J-Link、App 又坏了时的救命通道，**不经过 ESP8266**：

```text
PC  ->  R
PC  ->  START <size> <crc32> <version>
板  <-  ERASE...
板  <-  OK
PC  ->  1024 字节原始 bin，一块一块发
板  <-  K                    （每块一个 K）
...
板  <-  DONE                 （CRC 通过、PENDING 已写，随后复位安装）
```

接线：PC 的 USB-TTL `GND→GND`、`TXD→PA10`、`RXD→PA9`（**VCC 不要接**；模块跳线选 3.3V）。

---

## 5. MQTT 协议（F407）

### 5.1 主题

| Topic | 方向 | 说明 |
|---|---|---|
| `dash/01/ota` | PC → 板 | 固件：START / STREAM / DATA / END / ABORT / QUERY |
| `dash/01/ota/status` | 板 → PC | READY / OK START / ACK / OK INSTALL / ERR |
| `dash/01/res` | PC → 板 | 资源包：RES_START / RES_DATA / RES_END / RES_ABORT / RES_QUERY |
| `dash/01/res/status` | 板 → PC | OK RES START / ACK / OK RES INSTALL / RES ... |

主题定义在 `Core/Inc/app_config.h`。

### 5.2 固件命令

```text
START <size> <crc32> <version>     逐包 ACK 模式（稳，但慢）
STREAM <size> <crc32> <version>    流式，下载期间板子不发 MQTT
DATA <offset> <hex...>             每包最多 128 字节
END / ABORT / QUERY
```

板端回复示例：

```text
READY state=RUN ver=4 size=235940
OK START resume=0 size=235940
ACK 1024
OK INSTALL crc=12B29319
ERR -1 HEX        ← 载荷里有非 hex 字符（流错位）
ERR -2 off=256    ← 设备只写到 256，后面 offset 对不上
```

错误码：-1 参数、-2 偏移不连续、-3 超长、-4 Flash 失败、-5 CRC 错、-6 状态机、-7 掉电。

> **ACK 按窗口回**（`OTA_ACK_WINDOW = 1024`），不是每包一个：每个 ACK 都要一次完整的 `AT+CIPSEND` 握手（约 1.2 s），逐包确认会把 235 KB 拖到 45 分钟。

---

## 6. 资源包 OTA 的实现（配置 / 主题，秒级 + 自动回滚）

### 6.1 为什么要单独一条通道

235 KB 的整包固件过不了 ESP8266 的 AT 透传（实测见 §12）。而配置、主题这类东西只有几十字节到几 KB，这条链路绰绰有余。

| 内容 | 大小 | 通道 |
|---|---|---|
| 程序逻辑（LVGL、驱动、业务） | 235 KB | J-Link / 串口救援 |
| 配置、主题、资源包 | 几百 B ~ 几 KB | **MQTT `dash/01/res`** |

### 6.2 槽内布局

每个资源槽 128 KB（一个完整扇区），前 64 字节是头，其余是负载：

```text
+0x00  32B  hdr0   下载开始时写，state=RECEIVING
+0x20  32B  hdr1   收齐且 CRC 通过才写，state=READY   ← 完成标记
+0x40  ...        负载（"RPK1" 容器）
```

头部结构（32 字节）：`magic "RS01" | seq | version | state | len | crc32 | hdr_crc | reserved`。

`hdr_crc` 覆盖前 24 字节；读的时候先校验 magic 和 hdr_crc，再校验负载 CRC，三层都过才算这个槽有效。

### 6.3 回滚是怎么保证的

1. **新包只写非生效槽**，旧包一个字节都不动
2. `Res_Finish()` **先解析负载、再落 hdr1**：解析不过直接返回错误，旧包继续生效（失败不留痕）
3. 上电 `Res_Init()` 按 `seq` 从大到小扫两个槽，第一个「头部有效 + 负载 CRC 对 + 解析成功」的生效
4. 解析失败自动退到另一个槽；两个都坏则用默认值，仪表盘照常启动

因为写的是"另一个槽"，所以任何时刻至少有一份完整可用的包；因为 hdr1 最后写，所以下载中断电的槽会被自动忽略。

### 6.4 协议

```text
RES_START <len> <crc32> <version>
RES_DATA <offset> <hex...>        每包一个 ACK（包很小，不需要窗口）
RES_END
RES_ABORT
RES_QUERY
```

```text
OK RES START len=76 ver=1
ACK 128
OK RES INSTALL ver=1 seq=1 len=76
ERR -1 RES END                     ← 负载解析失败，旧包保持生效
RES active=135004160 ver=1 seq=1 len=76 kv=3
```

### 6.5 包格式

```text
"RPK1" | count u16 | 0 u16 | ( key[16] 定长 | vlen u16 | value ) × count
```

最多 16 项，key ≤ 16 字节，value ≤ 32 字节，整个负载 ≤ 128KB-64。

### 6.6 代码接口

```c
#include "res_store.h"

Res_Init();                           /* main() 里已在 OTA_Init() 之后调用 */
const char *v = Res_Value("theme");   /* 没配过返回 NULL，调用方给默认值 */
```

| 函数 | 说明 |
|---|---|
| `Res_Init()` | 扫描两槽、选生效槽、解析进内存 |
| `Res_Begin/Write/Finish/Abort` | 下载状态机（由 ota_net 调用） |
| `Res_Value(key)` | 取配置值 |
| `Res_Version/Seq/Len/ActiveAddr/Count` | 诊断 / 显示用 |

### 6.7 真机实测（2026-11-30）

```text
空片            RES active=0 ver=0 seq=0 len=0 kv=0
下发 v1(76B)    OK RES INSTALL ver=1 seq=1  -> active=0x080C0000（槽 A）
下发坏包(64B)   ERR -1 RES END             -> 仍 ver=1 seq=1（回滚，坏包没顶掉好包）
下发 v2(75B)    OK RES INSTALL ver=3 seq=2  -> active=0x080E0000（槽 B）
复位后          RES active=0x080E0000 ver=3 seq=2 kv=3（持久化 OK）
再发 v4         OK RES INSTALL ver=4 seq=3  -> active=0x080C0000（槽位轮换）
信息页           OTA v0 NONE pf0  RES v4 s3（屏幕上可见）
```

---

## 7. PC 工具 `tools/ota_tool.py`

依赖 Python 3.8+，**只用标准库**；CAN 部分需要 PCAN-Basic 的 `PCANBasic.dll`。

> 命令行里没有 `python` 时直接用 `ota_tool.cmd`（会自动找 py/python 或 DSH 自带 Python），下文把 `python ota_tool.py` 换成 `.\ota_tool.cmd` 即可。
> **PowerShell 里执行当前目录的程序要加 `.\`**，否则报"无法将 ... 识别为 cmdlet"。

| 子命令 | 用途 | 示例 |
|---|---|---|
| `pack` | HEX → BIN + CRC | `.\ota_tool.cmd pack "..\MDK-ARM\my project\my project.hex" -o app.bin` |
| `mkres` | 打包资源包 | `.\ota_tool.cmd mkres res.bin theme=dark bright=80 name=OTA-DASH` |
| `mqtt` | 固件 OTA（WiFi） | `.\ota_tool.cmd mqtt app.bin --version 4` |
| `res` | 资源包下发 | `.\ota_tool.cmd res res.bin --version 4` |
| `serial` | 串口救援烧录 | `.\ota_tool.cmd serial app.bin --port COM7 --version 4` |
| `can` | F103 CAN 升级 | `.\ota_tool.cmd can f103_A.bin --role 1 --version 2` |

`mqtt` 的关键参数：

| 参数 | 说明 |
|---|---|
| `--host/--port` | broker，默认 `broker.emqx.io:1883` |
| `--topic/--status-topic` | 与 `app_config.h` 保持一致 |
| `--chunk` | 每包字节数，**不要超过 128** |
| `--window` | 每 N 包等一个 ACK，默认 8（=1 KB） |
| `--stream` | 流式，无逐包 ACK |
| `--delay` | 包间隔，默认 0.05 s |
| `--version` | 写进元数据的版本号 |

工具内置的容错：

- 会话失败**自动重连**，按设备返回的 `resume` 续传，连续 3 次无进展才放弃
- `ERR -1 HEX` 原样重发同一包（设备没写进任何字节，重发是幂等的）
- `ERR -2 off=NNN` 自动对齐到 NNN 继续，不再整段作废
- `--stream` 模式边发边收状态，出错立刻显示，不会静默跑到 100%

---

## 8. 信息页的 OTA 行

信息页最后一行（`lvgl_app.c`）：

```text
OTA v0 NONE pf0  RES v4 s3
```

| 字段 | 含义 |
|---|---|
| `OTA vX` | **固件镜像**版本，来自 OTA 元数据（只有走完整包固件 OTA 才会变） |
| `NONE/RECV/WAIT/RUN/FAIL` | 固件 OTA 状态：无 / 接收中 / 待安装 / 运行中 / 失败 |
| `pfN` | 下载过程中掉电/失败次数 |
| `RES vX` | **资源包**版本，来自资源槽头 |
| `sN` | 资源包序号（seq），越大越新，用来决定哪个槽生效 |

两套版本号**完全独立**：资源包升级不动固件版本，固件升级也不动资源配置。

---

## 9. 首次烧录与上电验证

### 9.1 烧录顺序

1. 用 J-Link / Keil 把 `Bootloader/MDK-ARM/out/Bootloader.hex` 烧到 **0x08000000**
2. 把 `my project.hex` 烧到 **0x08010000**（hex 自带地址，直接 load）
3. 上电，USART1 应打印 `OTA Bootloader F407 v1.0` 和 `APP VALID...`，1.5 秒后跳 App

现成脚本：`tools\flash_f407.cmd`（全片擦除后依次烧两个 hex）。
> **不要用 Keil 的 "Erase Full Chip" 单独烧 App**，会把 Bootloader 和资源槽一起擦掉；用 Erase Sectors。

### 9.2 验证清单

| # | 操作 | 预期 |
|---|---|---|
| 1 | 只烧 Bootloader | 串口打印 `NO VALID APP, rescue mode` |
| 2 | 再烧 App | 打印 `APP VALID`，1.5 秒后屏幕点亮 |
| 3 | 复位后串口发 `R` | 进入 `RESCUE>`，救援通道可用 |
| 4 | `mqtt` 发一个小镜像 | 看到 `OK INSTALL` |
| 5 | 重启 | 信息页 `OTA` 行变 `RUN` 和新版本号 |
| 6 | `mkres` + `res` 发一个资源包 | `OK RES INSTALL`，信息页 `RES` 版本变化 |

---

## 10. 掉电与失败恢复

### 10.1 固件 OTA

| 时机 | 结果 |
|---|---|
| 下载中断电 | Slot A 未动；元数据 RECEIVING，重连可续传 |
| 写元数据时断电 | 两份副本至少一份有效 |
| 搬运 B→A 时断电 | 状态仍 PENDING，下次开机重搬 |
| 搬运完成写 INSTALLED 时断电 | 下次再搬一次（幂等） |
| 下载区 CRC 坏 | 标记 FAILED，保留 A，不擦 |
| **没有实现 A/B 双运行区回滚** | 只有一份运行区；新固件起不来时不能自动回旧版 |

### 10.2 资源包

| 时机 | 结果 |
|---|---|
| 下载中断电 | 只有 hdr0（RECEIVING），上电忽略该槽；旧包仍生效 |
| 写 hdr1 前断电 | 同上，旧包仍生效 |
| 新包解析失败 | `Res_Finish` 直接返回错误，旧包不切换 |
| 上电时新槽损坏 | 自动退到另一个槽 |
| 两个槽都损坏 | 用默认值，系统照常启动 |

---

## 11. F103 从机 OTA（CAN）

### 11.1 App 侧改动

- 链接地址改成 **0x08002800 / 0x6000**（两个 Target 的 IROM / OCR_RVCT4）
- `User/main.c` 在 `SystemInit()` 后加 `SCB->VTOR = 0x08002800U;`
- 主循环每 1 ms 轮询 CAN FIFO0，收到 `0x7A0 + [0x10, 角色, "OTA!", 0,0]` 就写 BKP 并复位

### 11.2 进入 Bootloader 的握手

```text
ID 0x7A0   DLC 8
10 01 4F 54 41 21 00 00      （角色 1=A，2=B）
```

App 校验通过后写 `BKP->DR1 = 0x4F54`、`BKP->DR2 = 0x4100 | role`，然后 `NVIC_SystemReset()`。
Bootloader 启动先读 BKP 并清零，读到标记就停在 CAN 升级模式。

### 11.3 CAN 协议（500 kbps，标准帧）

命令 **0x7A0**，应答 **0x7A1**：

| 命令 | 字节 | 说明 |
|---|---|---|
| INFO 0x12 | `12 (role<<6\|ver) crc0..crc3 sizeL sizeH` | 开始升级，size ≤ 24 KB |
| DATA 0x13 | `13 seq d0..d5` | 每帧 6 字节，seq 递增 |
| END 0x14 | `14 role 00 00 00 00 00 00` | 校验 CRC、写 PENDING、复位安装 |
| ABORT 0x15 / QUERY 0x16 | 任意 | 放弃 / 查询 |

应答：`[0]=0 ACK/1 ERR, [1]=命令, [2]=seq, [3..5]=已写字节(24位), [6]=role, [7]=错误码`。

### 11.4 烧录与注意事项

1. 烧 Bootloader 到 0x08000000
2. 烧 `out\A_0x200.hex`（A 板）或 `out\B_0x201.hex`（B 板）到 0x08002800
3. 升级：`python ota_tool.py can f103_A.bin --role 1 --version 2`

> ⚠️ A/B 两个 Target 共用 `out\` 目录。切换 Target 后 **必须 Rebuild**，否则 Keil 复用 `main.o`，B 会链接成 A 的代码（本项目实际踩过）。
> ⚠️ 不要用 A 的镜像烧 B。

---

## 12. ESP8266 链路实测边界（整包固件 OTA 走不通的原因）

2026-11-30 在真机上把三种发包方式都跑了一遍：

| 发送方式 | 实测结果 |
|---|---|
| 逐包 ACK（1.2–1.5 s/包） | 最好一次到 **21 KB** 后失联；满速约 **80 B/s**，235 KB 要 45 分钟 |
| 流式（10 包/s，无 ACK） | **256 字节**就丢包，后续 offset 全错位 |
| 窗口 8 包（1 KB 突发） | 第一个窗口就 `ERR -1 HEX`（帧收残），模块直接卡死 |

两个硬约束叠加：

1. **每个 ACK 都要一次完整 AT+CIPSEND 握手**（等 `>`、等 `SEND OK`），约 1.2 s →「小包慢发」上限 80 B/s
2. **模块收 1 KB 突发就会把 +IPD 帧收残** →「大包快发」直接把链路搞死

而且**失联后 MCU 复位救不回来**：`AT+RST` 和 J-Link 硬复位都无效，只有**断电**才能恢复（没有 EN 硬复位控制，模块跑飞后无法自救）。

### 要走通整包无线 OTA，需要：

1. **接 RTS/CTS 硬件流控**（这是丢包的直接原因：模块缓冲满了只能丢字节）
2. **把 ESP 的 EN/RST 接到 MCU**，固件加「连续 3 次 AT 超时 → 硬复位模块」
3. `+IPD` 解析改成按长度严格校验 + 校验失败整帧丢弃重同步

改完吞吐受 115200 限制，约 1 分钟能传完 236 KB。

**更省事的路**：USB-TTL（CH340）接 PA9/PA10，走 §4.5 串口救援，不经过 ESP，35 秒传完。

---

## 13. 常见问题

| 现象 | 原因 / 处理 |
|---|---|
| `.ota_tool.cmd` 报"无法识别为 cmdlet" | PowerShell 执行当前目录程序要加 `.\`；或先 `cd tools` |
| `flash_f407.cmd` 报"文件名、目录名或卷标语法不正确" | .cmd 必须是纯 ASCII；中文路径用 `D:\jlink` 联接 |
| J-Link 卡在 `Connecting to target` | 板子没电 / VTref 没接 / Keil 正在调试占用；断电重启板子 |
| 烧完 App 不跑 | 检查 IROM1=0x08010000、VTOR=0x10000 |
| 白屏 / 串口 `NO VALID APP` | Bootloader 的 App 合法性检查不认 CCM 栈；重烧新 Bootloader.hex |
| 一进中断就飞 | VTOR 没设对 |
| `ERR -1 HEX` | 载荷里有非 hex 字符 → 接收帧被截断/流错位（§15 已修） |
| `ERR -2 off=N` | 设备只写到 N，从 N 续传，不要从 0 重发 |
| `ERR -5 END` | bin 与 CRC 不匹配，重新 `pack`，确认发的是 bin 不是 hex |
| `no OK START` | broker/topic 不一致，或板子未 ONLINE；先看 status 主题 |
| 信息页 `OTA v0 NONE` 一直是 0 | 正常：固件从未走整包 OTA；资源包版本看 `RES vX sY` |
| 资源包发完屏幕不变 | 确认发的是 `res` 子命令；`RES_QUERY` 看 `ver/seq` 是否变化 |
| 升级后一直连不上 WiFi | ESP 模块卡死，**断电**重启（软件救不回） |

---

## 14. 文件清单

### 14.1 固件（`D:\my project`）

| 路径 | 说明 |
|---|---|
| `Core/Inc/ota_layout.h` | 元数据结构、状态码（Bootloader 共用） |
| `Core/Inc/ota.h`、`Core/Src/ota.c` | App 侧固件 OTA 核心 |
| `Core/Inc/ota_net.h`、`Core/Src/ota_net.c` | MQTT 协议层（固件 + 资源） |
| `Core/Inc/res_store.h`、`Core/Src/res_store.c` | 资源包双槽 + 回滚 |
| `Core/Src/mqtt_client.c` | MQTT 客户端 + TCP 流重组 |
| `Core/Src/cloud_task.c` | 主题订阅与分发 |
| `Core/Src/bsp_esp8266.c` | AT 透传、+IPD 取帧 |
| `Core/Src/lvgl_app.c` | 信息页（OTA / RES 版本显示） |
| `Bootloader/` | F407 Bootloader 工程与源码 |
| `tools/ota_tool.py` | PC 工具 |

### 14.2 产物

| 文件 | 地址 | 大小 |
|---|---|---|
| `Bootloader/MDK-ARM/out/Bootloader.hex` | 0x08000000 | 5.8 KB |
| `MDK-ARM/my project/my project.hex` | 0x08010000 | 235940 B |
| `tools/app_v7.bin` 等 | — | 各版本打包产物 |

---

## 15. 2026-11-30 修复记录

### 15.1 固件

| 问题 | 位置 | 处理 |
|---|---|---|
| `ERR -1 HEX` 根因：`+IPD` 半帧被消费，帧尾被后续 `ring_skip_to` 丢掉 → 流错位 | `bsp_esp8266.c` `ESP_Poll()` | 改成「整帧到齐才消费」，只 peek 不动 `s_tail` |
| `+IPD,` 头长度算错（写成 6，实际 5），长度少读一位 | `bsp_esp8266.c` | 修正为 5 |
| 16 KB 断点写元数据要擦扇区，PC 还在发，1 KB 环形缓冲必溢出 | `bsp_esp8266.c` | `RX_SIZE` 1024 → 4096 |
| 写失败后连续回上千条 ERR，把 ESP 刷死 | `ota_net.c` | 加 `s_dead`，只回一条 |
| ACK 太密（每包一次 AT 握手） | `ota_net.c` | 改成每 1024 字节一次（`OTA_ACK_WINDOW` + `s_ack_mark` 相对判断） |
| **F407 扇区号不等宽**，`(addr-0x08000000)/0x20000` 算错，实测把 Slot A 代码擦了 | `res_store.c` | 改查表 `res_sector_of()` |
| 资源槽原定 0x080A0000/0x080B0000，实为同一扇区 S9 | `res_store.h` | 改为 0x080C0000(S10) / 0x080E0000(S11) |
| 信息页只显示固件版本 | `lvgl_app.c` | 同一行加 `RES vX sY` |

### 15.2 PC 工具

| 改动 | 说明 |
|---|---|
| 断线自动重连续传 | 按设备 `resume` 继续，连续 3 次无进展才放弃 |
| 窗口 ACK | `--window N`（默认 8 包 = 1 KB），`ERR -2` 自动对齐 |
| `ERR -1 HEX` 重发 | 幂等重发同一包 |
| `--stream` 边发边收 | 出错立刻显示 |
| 新增 `mkres` / `res` | 资源包打包与下发 |
| `-u` 无缓冲 | 日志实时可见 |

### 15.3 批处理

`flash_f407.cmd` / `read_ota.cmd` / `read_flash.cmd` 原来是 **UTF-8 无 BOM**，cmd.exe 按 GBK 解析，中文路径 `D:\jlink驱动\...` 变乱码 → `文件名、目录名或卷标语法不正确`。

处理：建目录联接 `D:\jlink` → `D:\jlink驱动`，三个 .cmd 全部改成**纯 ASCII + CRLF**，并在文件里注明「必须保持 ASCII」。

---

## 16. 当前边界与后续可做

- **整包固件无线 OTA 不通**：受 ESP8266 链路限制（§12），需加流控或走串口
- **固件无 A/B 回滚**：只有一份运行区；资源包有回滚
- **Bootloader 不升级**：永远在 0x08000000，只能 J-Link 重烧
- **固件镜像上限 256 KB**：当前 236 KB，只剩约 20 KB；超了要把 LVGL 字体/图片挪到外部 Flash，或重划分区（需改 Bootloader）
- **F103 版本号只有 6 位**（0–63），INFO 帧要同时塞 role/size/CRC
- **公共 broker**：`broker.emqx.io`，正式使用请换自己的 EMQX/OneNET，并改 `app_config.h`
- **F103 目前由 PCAN 直接升级**，没有做「F407 收镜像再通过 CAN 转发」的中继

