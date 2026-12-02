/**
  ******************************************************************************
  * @file    ota_net.h
  * @brief   OTA 的 MQTT 传输层（把字符串命令翻译成 OTA_xxx 调用）
  *
  *  协议（纯文本，方便用 mosquitto_pub 手工调试）：
  *    下发 dash/01/ota：
  *      START <size> <crc32> <ver>
  *      DATA <offset> <hex...>        每包最多 128 字节（256 个 hex 字符）
  *      END
  *      ABORT
  *      QUERY
  *    上报 dash/01/ota/status：
  *      READY / OK START / PROGRESS / OK INSTALL / ERR <code> ...
  ******************************************************************************
  */
#ifndef OTA_NET_H
#define OTA_NET_H

#include <stdint.h>

/* MQTT 连上后调用：上报当前 OTA 状态 */
void    OTA_NetOnConnect(void);

/* cloud 任务收到 PUBLISH 后调用；topic 命中 OTA 主题返回 1 */
uint8_t OTA_NetHandleRes(const char *topic, const char *payload, uint16_t len);
uint8_t OTA_NetHandle(const char *topic, const char *payload, uint16_t len);

#endif /* OTA_NET_H */
