/**
  ******************************************************************************
  * @file    mqtt_client.h
  * @brief   极简 MQTT 3.1.1 客户端（仅 QoS0）：CONNECT / PUBLISH / SUBSCRIBE / PING
  *
  * 报文直接跑在 ESP8266 的 TCP 之上（AT+CIPSEND），不依赖 ESP-AT 的 MQTT 指令，
  * 所以老版本 AT 固件也能用。
  ******************************************************************************
  */
#ifndef MQTT_CLIENT_H
#define MQTT_CLIENT_H

#include <stdint.h>

uint8_t MQTT_Connect(const char *client_id);
uint8_t MQTT_Publish(const char *topic, const char *payload);
uint8_t MQTT_Subscribe(const char *topic);
uint8_t MQTT_Ping(void);

/* 从 TCP 流里取一条 PUBLISH（QoS0），返回 payload 长度，<0 表示没有 */
int16_t MQTT_Poll(char *topic, uint16_t tmax, char *payload, uint16_t pmax);

#endif /* MQTT_CLIENT_H */
