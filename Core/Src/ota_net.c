/**
  ******************************************************************************
  * @file    ota_net.c
  * @brief   OTA 的 MQTT 传输层实现
  *
  *  只在 cloud 任务上下文里跑，所以不需要加锁。
  *  数据包用 hex 而不是二进制：ESP8266 的 AT 透传对 0x00/0x0D/0x0A 很敏感，
  *  hex 全是可打印字符，MQTT broker 和串口都不会把它截断。
  ******************************************************************************
  */
#include "ota_net.h"
#include "ota.h"
#include "res_store.h"
#include "mqtt_client.h"
#include "app_config.h"
#include "cloud_task.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define OTA_NET_CHUNK   128U
#define OTA_ACK_WINDOW  1024U   /* 收满这么多字节才回一次 ACK */

static uint8_t  s_buf[OTA_NET_CHUNK];
static uint8_t  s_stream;       /* 1 = 流式：DATA 不逐包回 ACK */
static uint32_t s_ack_mark;     /* 上次回 ACK 时的偏移 */
static uint8_t  s_dead;         /* DATA 失败后置 1：本会话已废，不再回 ERR */

static const char *ota_state_name(uint16_t st)
{
    switch (st)
    {
    case OTA_STATE_RECEIVING: return "RECV";
    case OTA_STATE_PENDING:   return "WAIT";
    case OTA_STATE_INSTALLED: return "RUN";
    case OTA_STATE_FAILED:    return "FAIL";
    default:                  return "NONE";
    }
}

static void ota_reply(const char *fmt, ...)
{
    char buf[96];
    va_list ap;

    va_start(ap, fmt);
    (void)vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (!MQTT_Publish(CFG_TOPIC_OTA_STATUS, buf))
    {
        /* ESP 已经掉线时，至少让信息页从假在线变成 ERR，触发 cloud 重连 */
        g_cloud.state = CLOUD_ERROR;
    }
}

void OTA_NetOnConnect(void)
{
    const ota_meta_t *m = OTA_GetMeta();

    ota_reply("READY state=%s ver=%u size=%lu",
              ota_state_name(m->state),
              (unsigned)m->version,
              (unsigned long)m->size);
}

static int hex_nibble(char c)
{
    if ((c >= '0') && (c <= '9')) return c - '0';
    if ((c >= 'A') && (c <= 'F')) return c - 'A' + 10;
    if ((c >= 'a') && (c <= 'f')) return c - 'a' + 10;
    return -1;
}

/* 返回字节数，-1 = 格式错 */
static int hex_decode(const char *s, uint8_t *out, uint16_t max)
{
    uint16_t n = 0U;

    while ((*s != 0) && (s[1] != 0))
    {
        int hi = hex_nibble(s[0]);
        int lo = hex_nibble(s[1]);

        if ((hi < 0) || (lo < 0)) return -1;
        if (n >= max) return -1;

        out[n++] = (uint8_t)((hi << 4) | lo);
        s += 2;
    }

    if (*s != 0) return -1;       /* 奇数个字符 */
    return (int)n;
}

uint8_t OTA_NetHandle(const char *topic, const char *payload, uint16_t len)
{
    unsigned long size, crc, off;
    unsigned int  ver;
    int           r;

    if (strcmp(topic, CFG_TOPIC_OTA) != 0) return 0U;

    (void)len;

    if (strncmp(payload, "STREAM ", 7U) == 0)
    {
        s_dead = 0U;
        if (sscanf(payload, "STREAM %lu %lu %u", &size, &crc, &ver) != 3)
        {
            ota_reply("ERR %d STREAM", OTA_ERR_PARAM);
            return 1U;
        }

        r = OTA_Begin((uint32_t)size, (uint32_t)crc, (uint16_t)ver);
        if (r != OTA_OK)
        {
            ota_reply("ERR %d STREAM", r);
            return 1U;
        }

        s_stream   = 1U;
        s_ack_mark = OTA_GetWritten();
        ota_reply("OK START resume=%lu size=%lu",
                  (unsigned long)OTA_GetWritten(), size);
    }
    else if (strncmp(payload, "START ", 6U) == 0)
    {
        s_dead = 0U;
        if (sscanf(payload, "START %lu %lu %u", &size, &crc, &ver) != 3)
        {
            ota_reply("ERR %d START", OTA_ERR_PARAM);
            return 1U;
        }

        r = OTA_Begin((uint32_t)size, (uint32_t)crc, (uint16_t)ver);
        if (r != OTA_OK)
        {
            ota_reply("ERR %d START", r);
            return 1U;
        }

        s_stream   = 0U;
        s_ack_mark = OTA_GetWritten();
        ota_reply("OK START resume=%lu size=%lu",
                  (unsigned long)OTA_GetWritten(), size);
    }
    else if (strncmp(payload, "DATA ", 5U) == 0)
    {
        if (s_dead != 0U) return 1U;
        char hex[2U * OTA_NET_CHUNK + 4U];
        uint16_t n;

        if (sscanf(payload, "DATA %lu %259s", &off, hex) != 2)
        {
            ota_reply("ERR %d DATA", OTA_ERR_PARAM);
            return 1U;
        }
        /* ACK 丢失后的重发：offset 已经写过就直接补 ACK，不再解析 hex。
         * 这样即使重发包在 ESP 接收环里被截断，也不会回 ERR -1 HEX。 */
        if ((uint32_t)off < OTA_GetWritten())
        {
            if (s_stream == 0U)
            {
                ota_reply("ACK %lu", (unsigned long)OTA_GetWritten());
            }
            return 1U;
        }

        if (strlen(hex) > (2U * OTA_NET_CHUNK))
        {
            ota_reply("ERR %d HEXLEN", OTA_ERR_PARAM);
            return 1U;
        }

        r = hex_decode(hex, s_buf, OTA_NET_CHUNK);
        if (r < 0)
        {
            ota_reply("ERR %d HEX", OTA_ERR_PARAM);
            return 1U;
        }
        n = (uint16_t)r;


        r = OTA_Write((uint32_t)off, s_buf, n);
        if (r != OTA_OK)
        {
            uint32_t written = OTA_GetWritten();

            s_dead   = 1U;
            s_stream = 0U;
            OTA_Abort();
            ota_reply("ERR %d off=%lu", r, (unsigned long)written);
            return 1U;
        }

        if (s_stream == 0U)
        {
            uint32_t after = (uint32_t)off + (uint32_t)n;

            /* 窗口确认：每收 OTA_ACK_WINDOW 字节回一次 ACK。每个 ACK 都要一次
             * AT+CIPSEND（约 1 秒），1843 个包就是 45 分钟；按窗口回可以把 AT
             * 流量降到 1/8，也大幅降低把 ESP 刷死的概率。 */
            if (((after - s_ack_mark) >= OTA_ACK_WINDOW) ||
                (after >= OTA_GetMeta()->size))
            {
                s_ack_mark = after;
                ota_reply("ACK %lu", (unsigned long)after);
            }
        }
    }
    else if (strncmp(payload, "END", 3U) == 0)
    {
        s_stream = 0U;
        r = OTA_Finish();
        if (r == OTA_OK)
        {
            ota_reply("OK INSTALL crc=%08lX", (unsigned long)OTA_GetMeta()->crc32);
            OTA_Reboot(300U);          /* 让 MQTT 回复先发完再重启 */
        }
        else
        {
            ota_reply("ERR %d END", r);
        }
    }
    else if (strncmp(payload, "ABORT", 5U) == 0)
    {
        s_stream = 0U;
        OTA_Abort();
        ota_reply("OK ABORT");
    }
    else if (strncmp(payload, "QUERY", 5U) == 0)
    {
        const ota_meta_t *m = OTA_GetMeta();

        ota_reply("STATUS state=%s ver=%u size=%lu progress=%lu fail=%lu",
                  ota_state_name(m->state),
                  (unsigned)m->version,
                  (unsigned long)m->size,
                  (unsigned long)m->progress,
                  (unsigned long)m->fail_cnt);
    }
    else
    {
        ota_reply("ERR %d CMD", OTA_ERR_PARAM);
    }

    return 1U;
}

/*==============================================================================
 * 资源/配置包通道（dash/01/res）
 *
 * 包很小（几百字节 ~ 几 KB），所以保持"每包一个 ACK"，不需要窗口确认。
 * 落盘走 Res_*：A/B 双槽，新包写非生效槽，旧包留着，解析失败自动回滚。
 *============================================================================*/
static void res_reply(const char *fmt, ...)
{
    char buf[96];
    va_list ap;

    va_start(ap, fmt);
    (void)vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (!MQTT_Publish(CFG_TOPIC_RES_STATUS, buf))
    {
        g_cloud.state = CLOUD_ERROR;
    }
}

uint8_t OTA_NetHandleRes(const char *topic, const char *payload, uint16_t len)
{
    unsigned long size, crc, off;
    unsigned int  ver;
    int           r;

    if (strcmp(topic, CFG_TOPIC_RES) != 0) return 0U;
    (void)len;

    if (strncmp(payload, "RES_START ", 10U) == 0)
    {
        if (sscanf(payload, "RES_START %lu %lu %u", &size, &crc, &ver) != 3)
        {
            res_reply("ERR %d RES START", RES_ERR_PARAM);
            return 1U;
        }
        r = Res_Begin((uint32_t)size, (uint32_t)crc, (uint16_t)ver);
        if (r != RES_OK)
        {
            res_reply("ERR %d RES START", r);
            return 1U;
        }
        res_reply("OK RES START len=%lu ver=%u", size, ver);
    }
    else if (strncmp(payload, "RES_DATA ", 9U) == 0)
    {
        char hex[2U * OTA_NET_CHUNK + 4U];
        uint16_t n;

        if (sscanf(payload, "RES_DATA %lu %259s", &off, hex) != 2)
        {
            res_reply("ERR %d RES DATA", RES_ERR_PARAM);
            return 1U;
        }
        if ((uint32_t)off < Res_Written())
        {
            res_reply("ACK %lu", (unsigned long)Res_Written());
            return 1U;
        }
        r = hex_decode(hex, s_buf, OTA_NET_CHUNK);
        if (r < 0)
        {
            res_reply("ERR %d RES HEX", RES_ERR_PARAM);
            return 1U;
        }
        n = (uint16_t)r;

        r = Res_Write((uint32_t)off, s_buf, n);
        if (r != RES_OK)
        {
            uint32_t written = Res_Written();

            Res_Abort();
            res_reply("ERR %d RES off=%lu", r, (unsigned long)written);
            return 1U;
        }
        res_reply("ACK %lu", (unsigned long)((uint32_t)off + (uint32_t)n));
    }
    else if (strncmp(payload, "RES_END", 7U) == 0)
    {
        r = Res_Finish();
        if (r == RES_OK)
        {
            res_reply("OK RES INSTALL ver=%u seq=%lu len=%lu",
                      (unsigned)Res_Version(), (unsigned long)Res_Seq(),
                      (unsigned long)Res_Len());
        }
        else
        {
            res_reply("ERR %d RES END", r);
        }
    }
    else if (strncmp(payload, "RES_ABORT", 9U) == 0)
    {
        Res_Abort();
        res_reply("OK RES ABORT");
    }
    else if (strncmp(payload, "RES_QUERY", 9U) == 0)
    {
        res_reply("RES active=%lu ver=%u seq=%lu len=%lu kv=%u",
                  (unsigned long)Res_ActiveAddr(), (unsigned)Res_Version(),
                  (unsigned long)Res_Seq(), (unsigned long)Res_Len(),
                  (unsigned)Res_Count());
    }
    else
    {
        res_reply("ERR %d RES CMD", RES_ERR_PARAM);
    }

    return 1U;
}
