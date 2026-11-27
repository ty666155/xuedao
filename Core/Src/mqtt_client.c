/**
  ******************************************************************************
  * @file    mqtt_client.c
  * @brief   极简 MQTT 3.1.1 客户端实现（QoS0）
  ******************************************************************************
  */
#include "mqtt_client.h"
#include "bsp_esp8266.h"
#include "app_config.h"
#include "main.h"
#include <string.h>

#define MQTT_BUF    384U

static uint8_t s_rx[MQTT_BUF];

/*==============================================================================
 * 1. 工具
 *============================================================================*/
static uint16_t enc_remaining(uint8_t *p, uint32_t len)
{
    uint16_t n = 0U;

    do
    {
        uint8_t b = (uint8_t)(len % 128U);
        len /= 128U;
        if (len) b |= 0x80U;
        p[n++] = b;
    } while (len);

    return n;
}

static uint16_t put_str(uint8_t *p, const char *s)
{
    uint16_t n = (uint16_t)strlen(s);

    p[0] = (uint8_t)(n >> 8);
    p[1] = (uint8_t)(n & 0xFFU);
    memcpy(&p[2], s, n);
    return (uint16_t)(n + 2U);
}

/*==============================================================================
 * 2. 连接
 *============================================================================*/
uint8_t MQTT_Connect(const char *client_id)
{
    uint8_t  body[128];
    uint8_t  out[160];
    uint16_t i = 0U, n;
    uint32_t t0;

    body[i++] = 0x00U; body[i++] = 0x04U;
    memcpy(&body[i], "MQTT", 4U); i = (uint16_t)(i + 4U);
    body[i++] = 0x04U;                        /* 协议级别 3.1.1 */
    body[i++] = 0x02U;                        /* Clean Session */
    body[i++] = 0x00U; body[i++] = (uint8_t)CFG_MQTT_KEEPALIVE;
    i = (uint16_t)(i + put_str(&body[i], client_id));

    out[0] = 0x10U;
    n = enc_remaining(&out[1], i);
    memcpy(&out[1U + n], body, i);

    if (!ESP_TcpSend(out, (uint16_t)(1U + n + i))) return 0U;

    /* 等 CONNACK：20 02 00 00 */
    t0 = HAL_GetTick();
    while ((HAL_GetTick() - t0) < 3000U)
    {
        int16_t r;

        ESP_Poll();
        r = ESP_Read(s_rx, sizeof(s_rx));
        if (r >= 4)
        {
            if (s_rx[0] == 0x20U) return (s_rx[3] == 0x00U) ? 1U : 0U;
        }
        HAL_Delay(10U);
    }
    return 0U;
}

/*==============================================================================
 * 3. 发布
 *============================================================================*/
uint8_t MQTT_Publish(const char *topic, const char *payload)
{
    uint8_t  body[256];
    uint8_t  out[300];
    uint16_t i = 0U, n, pl;

    pl = (uint16_t)strlen(payload);
    i = put_str(body, topic);
    if ((i + pl) > sizeof(body)) return 0U;
    memcpy(&body[i], payload, pl);
    i = (uint16_t)(i + pl);

    out[0] = 0x30U;                           /* PUBLISH, QoS0 */
    n = enc_remaining(&out[1], i);
    memcpy(&out[1U + n], body, i);

    return ESP_TcpSend(out, (uint16_t)(1U + n + i));
}

/*==============================================================================
 * 4. 订阅
 *============================================================================*/
uint8_t MQTT_Subscribe(const char *topic)
{
    uint8_t  body[128];
    uint8_t  out[160];
    uint16_t i = 0U, n;

    body[i++] = 0x00U; body[i++] = 0x01U;     /* packet id */
    i = (uint16_t)(i + put_str(&body[i], topic));
    body[i++] = 0x00U;                        /* QoS0 */

    out[0] = 0x82U;                           /* SUBSCRIBE */
    n = enc_remaining(&out[1], i);
    memcpy(&out[1U + n], body, i);

    return ESP_TcpSend(out, (uint16_t)(1U + n + i));
}

/*==============================================================================
 * 5. 心跳
 *============================================================================*/
uint8_t MQTT_Ping(void)
{
    uint8_t p[2] = { 0xC0U, 0x00U };
    return ESP_TcpSend(p, 2U);
}

/*==============================================================================
 * 6. 解析下行 PUBLISH
 *============================================================================*/
int16_t MQTT_Poll(char *topic, uint16_t tmax, char *payload, uint16_t pmax)
{
    int16_t  r;
    uint16_t i, tl, pl;

    ESP_Poll();
    r = ESP_Read(s_rx, sizeof(s_rx));
    if (r <= 0) return -1;

    if ((s_rx[0] & 0xF0U) != 0x30U) return -1;   /* 只处理 PUBLISH */

    /* 跳过可变长度字段 */
    i = 1U;
    while ((i < (uint16_t)r) && (s_rx[i] & 0x80U) && (i < 4U)) i++;
    i++;

    if ((i + 2U) > (uint16_t)r) return -1;
    tl = (uint16_t)(((uint16_t)s_rx[i] << 8) | s_rx[i + 1U]);
    i = (uint16_t)(i + 2U);
    if ((i + tl) > (uint16_t)r) return -1;

    if (tl >= tmax) tl = (uint16_t)(tmax - 1U);
    memcpy(topic, &s_rx[i], tl);
    topic[tl] = 0;

    /* 跳过主题，剩下的就是 payload */
    {
        uint16_t tlen = (uint16_t)(((uint16_t)s_rx[i - 2U] << 8) | s_rx[i - 1U]);
        i = (uint16_t)(i + tlen);
    }

    if (i > (uint16_t)r) return -1;
    pl = (uint16_t)((uint16_t)r - i);
    if (pl >= pmax) pl = (uint16_t)(pmax - 1U);
    memcpy(payload, &s_rx[i], pl);
    payload[pl] = 0;

    return (int16_t)pl;
}
