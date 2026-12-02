/**
  ******************************************************************************
  * @file    app_config.h
  * @brief   联网配置：WiFi 与 MQTT（改这里就行，不用动代码）
  ******************************************************************************
  */
#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/* ===== 1. WiFi ===== */
/* 调试开关：1 = 上电直接进 USB<->ESP 透传模式（不跑界面），0 = 正常仪表盘 */
#define ESP_BRIDGE_MODE     0

/* 诊断开关：1 = 上电先用 USART1(115200) 打印 ESP8266 诊断，约 8 秒，然后继续正常启动
 * 内容：USART3 寄存器/NVIC、静默期收字节数、逐个波特率试 AT、最近 64 字节抓包、结论 */
#define ESP_DIAG_MODE       0

/* 中文热点名建议写成 UTF-8 的 \x 转义：直接写中文会依赖编辑器编码，
 * 若 Keil 按 GBK 保存就会发出 GBK 字节，模块按 UTF-8 匹配不上，报 WIFI3 */
#include "app_config_local.h"   /* 真实 WiFi SSID/密码在本地，仓库里只有 .example */


/* ===== 2. MQTT 服务器 =====
 * 默认用公共测试服务器 broker.emqx.io:1883（明文 TCP，不用 TLS）
 * 换成自己的 OneNET / EMQX / Mosquitto 时只改这两个宏 */
/* 本地 broker：电脑在手机热点里的地址，改网络后这里要跟着改 */
#define CFG_MQTT_HOST       "broker.emqx.io"
#define CFG_MQTT_PORT       1883

/* ===== 3. 客户端与主题 =====
 * 公共服务器上主题是公开的，建议把 01 换成学号，避免和别人撞车 */
#define CFG_MQTT_CLIENT_ID  "f407_dash_01"
#define CFG_TOPIC_PUB       "dash/01/data"     /* 上报：车速/转速/水温 */
#define CFG_TOPIC_SUB       "dash/01/cmd"      /* 下发：sim / manual */
#define CFG_TOPIC_OTA       "dash/01/ota"      /* OTA command/data */
#define CFG_TOPIC_OTA_STATUS "dash/01/ota/status"
#define CFG_TOPIC_RES          "dash/01/res"         /* 资源/配置包 */
#define CFG_TOPIC_RES_STATUS   "dash/01/res/status"  /* 资源包状态 */ /* OTA status report */

/* ===== 4. 节奏 ===== */
#define CFG_MQTT_KEEPALIVE  120U     /* MQTT 心跳周期（秒） */
#define CFG_PUB_PERIOD_MS   300U   /* 上报周期 */
#define CFG_PING_PERIOD_MS  30000U  /* MQTT 心跳 */
#define CFG_RETRY_PERIOD_MS 5000U   /* 断线重连间隔 */

#endif /* APP_CONFIG_H */
