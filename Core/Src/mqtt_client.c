/**
  ******************************************************************************
  * @file    mqtt_client.c
  * @brief   极简 MQTT 3.1.1 客户端实现（QoS0），带 TCP 流重组
  *
  *  旧版一次 ESP_Read 只解析一个 PUBLISH，如果 broker 把两个 PUBLISH
  *  合并到一个 +IPD 帧里，第二个就丢了；OTA 每 50ms 一包，丢一包就断。
  *  这里改成"流缓冲 + 完整报文解析"：
  *     ESP_Read -> s_st[] -> 按 remaining length 取整包 -> 只消费整包，余下留到下次
  ******************************************************************************
  */
#include "mqtt_client.h"
#include "bsp_esp8266.h"
#include "app_config.h"
#include "main.h"
#include <string.h>

#define MQTT_STREAM   768U   /* 至少能放一个 512B +IPD 帧，再留一点余量 */

static uint8_t  s_st[MQTT_STREAM];
static uint16_t s_st_len;

typedef struct
{
    uint8_t  type;         /* 高 4 位报文类型，0x30 = PUBLISH */
    uint16_t total;        /* 整包字节数 */
    uint16_t topic_off;    /* 主题长度字段在 s_st 中的偏移 */
    uint16_t topic_len;
    uint16_t payload_off;
    uint16_t payload_len;
} mqtt_pkt_t;

/*==============================================================================
 * 1. 流缓冲
 *============================================================================*/
static void mqtt_stream_reset(void)
{
    s_st_len = 0U;
}

static void mqtt_consume(uint16_t n)
{
    if (n >= s_st_len) { s_st_len = 0U; return; }
    memmove(s_st, &s_st[n], (uint16_t)(s_st_len - n));
    s_st_len = (uint16_t)(s_st_len - n);
}

/* 从 ESP 取一帧 TCP 数据追加到流缓冲；返回 1 = 有新数据 */
static uint8_t mqtt_fill(void)
{
    uint8_t tmp[512];
    int16_t r;

    ESP_Poll();
    r = ESP_Read(tmp, sizeof(tmp));
    if (r <= 0) return 0U;

    if (((uint16_t)r + s_st_len) > MQTT_STREAM)
    {
        /* 缓冲里的包一直不完整，丢掉重新同步，避免越界 */
        s_st_len = 0U;
    }
    if ((uint16_t)r > MQTT_STREAM) r = (int16_t)MQTT_STREAM;

    memcpy(&s_st[s_st_len], tmp, (uint16_t)r);
    s_st_len = (uint16_t)(s_st_len + (uint16_t)r);
    return 1U;
}

/* 解析一个完整报文：1 = 成功，0 = 数据不够，-1 = 坏包（已丢弃） */
static int mqtt_parse(mqtt_pkt_t *p)
{
    uint16_t i, n;
    uint32_t rem, mult;
    uint8_t  b;

    if (s_st_len < 2U) return 0;

    i    = 1U;
    rem  = 0U;
    mult = 1U;
    n    = 0U;

    do
    {
        if (i >= s_st_len) return 0;
        b = s_st[i++];
        rem += (uint32_t)(b & 0x7FU) * mult;
        mult *= 128U;
        n++;
        if (n > 4U) { mqtt_stream_reset(); return -1; }
    } while ((b & 0x80U) != 0U);

    if (rem > (uint32_t)(MQTT_STREAM - i)) { mqtt_stream_reset(); return -1; }

    p->total = (uint16_t)(i + rem);
    if (p->total > s_st_len) return 0;

    p->type = (uint8_t)(s_st[0] & 0xF0U);
    p->topic_off = p->topic_len = 0U;
    p->payload_off = p->payload_len = 0U;

    if (p->type == 0x30U)                  /* PUBLISH */
    {
        if ((i + 2U) > p->total) { mqtt_consume(p->total); return -1; }

        p->topic_off = i;
        p->topic_len = (uint16_t)(((uint16_t)s_st[i] << 8) | s_st[i + 1U]);
        p->payload_off = (uint16_t)(i + 2U + p->topic_len);

        if (p->payload_off > p->total) { mqtt_consume(p->total); return -1; }
        p->payload_len = (uint16_t)(p->total - p->payload_off);
    }
    else
    {
        /* CONNACK / SUBACK / PINGRESP: body starts at i, length = total - i */
        p->payload_off = i;
        p->payload_len = (uint16_t)(p->total - i);
    }

    return 1;
}

/*==============================================================================
 * 2. 工具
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
 * 3. 连接
 *============================================================================*/
uint8_t MQTT_Connect(const char *client_id)
{
    uint8_t  body[128];
    uint8_t  out[160];
    uint16_t i = 0U, n;
    uint32_t t0;
    mqtt_pkt_t p;
    int r;

    mqtt_stream_reset();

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
        if (!mqtt_fill()) { HAL_Delay(10U); continue; }

        r = mqtt_parse(&p);
        if (r == 1)
        {
            if ((p.type == 0x20U) && (p.payload_len >= 2U))
            {
                uint8_t ok = (uint8_t)(s_st[p.payload_off + 1U] == 0x00U);
                mqtt_consume(p.total);
                return ok;
            }
            mqtt_consume(p.total);
        }
    }
    return 0U;
}

/*==============================================================================
 * 4. 发布 / 订阅 / 心跳
 *============================================================================*/
uint8_t MQTT_Publish(const char *topic, const char *payload)
{
    uint8_t  body[256];
    uint8_t  out[300];
    uint16_t i, n, pl;

    pl = (uint16_t)strlen(payload);
    i  = put_str(body, topic);
    if ((i + pl) > sizeof(body)) return 0U;
    memcpy(&body[i], payload, pl);
    i = (uint16_t)(i + pl);

    out[0] = 0x30U;                           /* PUBLISH, QoS0 */
    n = enc_remaining(&out[1], i);
    memcpy(&out[1U + n], body, i);

    return ESP_TcpSend(out, (uint16_t)(1U + n + i));
}

uint8_t MQTT_Subscribe(const char *topic)
{
    uint8_t  body[128];
    uint8_t  out[160];
    uint16_t i = 0U, n;

    static uint16_t s_pid = 1U;

    body[i++] = (uint8_t)(s_pid >> 8);
    body[i++] = (uint8_t)(s_pid & 0xFFU);
    s_pid++;
    if (s_pid == 0U) s_pid = 1U;
    i = (uint16_t)(i + put_str(&body[i], topic));
    body[i++] = 0x00U;                        /* QoS0 */

    out[0] = 0x82U;                           /* SUBSCRIBE */
    n = enc_remaining(&out[1], i);
    memcpy(&out[1U + n], body, i);

    return ESP_TcpSend(out, (uint16_t)(1U + n + i));
}

uint8_t MQTT_Ping(void)
{
    uint8_t p[2] = { 0xC0U, 0x00U };
    return ESP_TcpSend(p, 2U);
}

/*==============================================================================
 * 5. 解析下行 PUBLISH
 *============================================================================*/
int16_t MQTT_Poll(char *topic, uint16_t tmax, char *payload, uint16_t pmax)
{
    uint8_t guard;
    mqtt_pkt_t p;
    int r;

    for (guard = 0U; guard < 16U; guard++)
    {
        r = mqtt_parse(&p);
        if (r == 0)
        {
            if (!mqtt_fill()) return -1;
            continue;
        }
        if (r < 0) continue;

        if (p.type == 0x30U)
        {
            uint16_t tl = p.topic_len;
            uint16_t pl = p.payload_len;

            if (tl >= tmax) tl = (uint16_t)(tmax - 1U);
            memcpy(topic, &s_st[p.topic_off + 2U], tl);
            topic[tl] = 0;

            if (pl >= pmax) pl = (uint16_t)(pmax - 1U);
            memcpy(payload, &s_st[p.payload_off], pl);
            payload[pl] = 0;

            mqtt_consume(p.total);
            return (int16_t)pl;
        }

        mqtt_consume(p.total);                /* PINGRESP / SUBACK 等，丢掉 */
    }

    return -1;
}
