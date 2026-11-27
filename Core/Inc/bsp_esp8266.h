/**
  ******************************************************************************
  * @file    bsp_esp8266.h
  * @brief   ESP8266 AT 驱动（USART6 + 中断接收 + TCP 透传）
  *
  * 只支持最常用的一条链路：
  *   AT -> CWMODE -> CWJAP -> CIPMUX=0 -> CIPSTART -> CIPSEND
  * 收到的数据按 "+IPD,<len>:<payload>" 解析成一个个 TCP 帧。
  *
  * 注意：AT 指令是阻塞的（带超时），只能在 cloud 任务里调用，不能在中断/UI 里调。
  ******************************************************************************
  */
#ifndef BSP_ESP8266_H
#define BSP_ESP8266_H

#include <stdint.h>
#include "usart.h"

typedef enum
{
    ESP_ST_OFF = 0,
    ESP_ST_AT,
    ESP_ST_WIFI,
    ESP_ST_TCP,
    ESP_ST_ERROR
} esp_state_t;

void        ESP_Init(void);
void        ESP_Bridge(void);
UART_HandleTypeDef *ESP_GetUart(void);   /* USART1(USB) <-> USART6(ESP) 透传，不返回 */
uint8_t     ESP_Connect(void);                 /* 阻塞连接，成功返回 1 */
uint8_t     ESP_TcpSend(const uint8_t *d, uint16_t n);
void        ESP_Poll(void);                    /* 解析 +IPD / CLOSED */
int16_t     ESP_Read(uint8_t *buf, uint16_t max);  /* 取一帧，无数据返回 -1 */
void        ESP_Close(void);
void        ESP_Diag(void);                    /* 上电诊断：串口打印，跑完恢复 115200 */
esp_state_t ESP_GetState(void);
const char *ESP_GetErr(void);
uint32_t    ESP_GetTxCount(void);
uint32_t    ESP_GetErrCount(void);

/* 诊断量（可直接在信息页 / J-Link 里看） */
extern volatile uint32_t g_esp_rx_bytes;   /* 累计收到的字节数 */
extern volatile uint32_t g_esp_baud;       /* 当前波特率 */
extern volatile uint8_t  g_esp_sniff[64];  /* 最近 64 字节抓包 */
extern volatile uint32_t g_esp_sniff_w;
extern char             g_esp_diag[32];   /* 最近一次 AT 失败原因分类，显示在信息页 */

#endif /* BSP_ESP8266_H */
