# 车载数字仪表盘（STM32F407 + LVGL）

基于 STM32F407ZGT6 的车载数字仪表盘：FreeRTOS + LVGL 图形界面，CAN 总线接收车速/转速/水温/按键，
ESP8266 通过 MQTT 上报数据。

## 硬件

| 部件 | 说明 |
|---|---|
| MCU | STM32F407ZGT6 |
| 显示 | 3.2 寸 ILI9341 横屏（FSMC NE4/A6，J6 排线）+ XPT2046 触摸 |
| CAN 收发器 | TJA1050，接 CAN1（PB8 = RX，PB9 = TX） |
| 无线 | ESP8266，USART3（PB10/PB11）AT 指令，MQTT |

## 软件栈

- FreeRTOS（CMSIS-RTOS v1 封装）
- LVGL 8.x（含中文字体）
- STM32F4xx HAL
- Keil MDK，**ARMCC V5.06 (AC5)** 编译

## 目录结构

```
Core/         应用代码（main、can、lvgl_app、bsp_esp8266、mqtt_client…）
Drivers/      STM32 HAL + CMSIS
LVGL/         图形库
Middlewares/  FreeRTOS
MDK-ARM/      Keil 工程（.uvprojx）
```

## 编译

1. 用 Keil MDK 打开 `MDK-ARM/my project.uvprojx`
2. 首次编译前先配置本地参数（见下）
3. Build，然后下载到板子

## 本地配置（重要）

WiFi 账号密码不在仓库里。编译前先：

```cmd
copy Core\Inc\app_config_local.h.example Core\Inc\app_config_local.h
```

然后编辑 `app_config_local.h` 填入 SSID 与密码。该文件已被 `.gitignore` 排除。

## CAN 协议（500 kbit/s）

**仪表盘为接收端**，等待两块 F103 从机发送：

| ID | 方向 | 定义 |
|---|---|---|
| `0x200` | F103-A → 仪表 | `d[0]<<8\|d[1]` 车速 km/h（大端 u16）<br>`d[2]<<8\|d[3]` 转速 rpm<br>`d[4]` 水温 °C（int8，有符号） |
| `0x201` | F103-B → 仪表 | `d[0]` 按键位图 |
| `0x7FF` | 仪表 → 总线 | 调试心跳，每 3 秒一帧，固定 `11 22 33 44 55 66 77 88` |

波特率：`PCLK1 42 MHz ÷ Prescaler 7 ÷ 12 TQ (1+9+2) = 500 kbit/s`

上电会先做 `CAN_PinScan`：PA11/PA12 与 PB8/PB9 各监听 1.2 秒，自动选有数据的那组，
结果从 USART1（115200）打印。

## 串口调试

USART1 115200，每秒打印一行：

```
CAN MSR=0x... ESR=0x... TSR=0x... RF0R=0x... rx200=N rx201=N TX=OK
```

`rx200`/`rx201` 每收到一帧加一，是判断总线是否真的通了的硬指标；
`TX=OK` 表示心跳帧被总线应答，`TX=NCK` 表示没人应答（接线/波特率/终端电阻问题）。

## 用 PCAN 联调

不接从机时，可以用 PCAN-USB 模拟 F103 发数据，验证整车链路：

```
初始化 PCAN_USBBUS1 @ 500 kbit/s
发 0x200：[车速高字节, 车速低字节, 转速高字节, 转速低字节, 水温(int8), 0, 0, 0]
发 0x201：[按键位图, 0, 0, 0, 0, 0, 0, 0]
```


## 远程监控（WiFi / MQTT）

板子每 300 ms 往 `dash/01/data` 发一帧车况 JSON，PC 上用仓库自带脚本就能看：

```bat
python tools\mqtt_monitor.py
```

- 完整说明：[远程监控说明.md](远程监控说明.md)
- 脚本：`tools\mqtt_monitor.py`（只用标准库，不用 pip；带掉线看门狗和 CSV 记录）
- 想同时看主板健康（剩余堆 / CAN 计数 / 复位原因），按说明加 `dash/01/status` 主题

## 文档

- 交接/进度：[交接文档_2026-12-01.md](交接文档_2026-12-01.md)
- 协议细节：[项目协议与技术说明.md](项目协议与技术说明.md)
- 远程监控：[远程监控说明.md](远程监控说明.md)
- 问题记录：`..\车载仪表盘系统bug\车载仪表盘系统_Bug记录.txt`

## OTA 升级

- 完整说明：[OTA升级说明.md](OTA升级说明.md)
- Bootloader 工程：`Bootloader\MDK-ARM\Bootloader.uvprojx`
- PC 工具：`tools\ota_tool.py` / `tools\ota_tool.cmd`
