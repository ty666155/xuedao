/**
  ******************************************************************************
  * @file    cloud_task.c
  * @brief   联网任务：ESP8266 连接 + MQTT 上报/命令
  *
  * 任何一步失败都回到 CLOUD_ERROR，等下一轮重连，不影响界面
  ******************************************************************************
  */
#include "cloud_task.h"
#include "bsp_esp8266.h"
#include "mqtt_client.h"
#include "ota_net.h"
#include "ota.h"
#include "app_config.h"
#include "can.h"
#include "lvgl_app.h"
#include "main.h"

#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

cloud_status_t g_cloud;

static volatile int8_t s_mode_req = -1;

/*==============================================================================
 * 1. 状态名 / 模式请求
 *============================================================================*/
const char *Cloud_StateName(void)
{
    switch (g_cloud.state)
    {
    case CLOUD_CONNECTING: return "CONN";
    case CLOUD_ONLINE:     return "ONLN";
    case CLOUD_ERROR:      return "ERR";
    default:               return "OFF";
    }
}

int8_t Cloud_TakeModeRequest(void)
{
    int8_t v = s_mode_req;
    s_mode_req = -1;
    return v;
}

/*==============================================================================
 * 2. 命令处理
 *============================================================================*/
static void cloud_on_cmd(const char *payload)
{
    if (strcmp(payload, "sim") == 0)         s_mode_req = 0;
    else if (strcmp(payload, "manual") == 0) s_mode_req = 1;
    else if (strcmp(payload, "0") == 0)      s_mode_req = 0;
    else if (strcmp(payload, "1") == 0)      s_mode_req = 1;
}

/*==============================================================================
 * 3. 任务
 *============================================================================*/
static void cloud_task(void *arg)
{
    uint32_t last_pub = 0U;
    uint32_t last_ping = 0U;
    uint32_t last_try = 0U;
    uint32_t now;
    char     json[96];
    char     cmd_topic[32];
    char     cmd_payload[320];

    (void)arg;

    ESP_Init();
    g_cloud.state = CLOUD_OFF;

    for (;;)
    {
        now = HAL_GetTick();

        if (g_cloud.state != CLOUD_ONLINE)
        {
            if ((now - last_try) >= CFG_RETRY_PERIOD_MS)
            {
                last_try = now;
                g_cloud.state = CLOUD_CONNECTING;

                if (ESP_Connect() && MQTT_Connect(CFG_MQTT_CLIENT_ID))
                {
                    (void)MQTT_Subscribe(CFG_TOPIC_SUB);
                    (void)MQTT_Subscribe(CFG_TOPIC_OTA);
        (void)MQTT_Subscribe(CFG_TOPIC_RES);
                    OTA_NetOnConnect();
                    g_cloud.state = CLOUD_ONLINE;
                    g_cloud.err[0] = 0;
                    last_pub  = now - CFG_PUB_PERIOD_MS;
                    last_ping = now;
                }
                else
                {
                    const char *e = ESP_GetErr();
                    uint8_t k = 0U;

                    g_cloud.state = CLOUD_ERROR;
                    g_cloud.err_cnt++;

                    while (e[k] && (k < sizeof(g_cloud.err) - 1U))
                    {
                        g_cloud.err[k] = e[k];
                        k++;
                    }
                    g_cloud.err[k] = 0;
                }
            }

            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        /* 在线：收命令 */
        while (MQTT_Poll(cmd_topic, sizeof(cmd_topic), cmd_payload, sizeof(cmd_payload)) >= 0)
        {
            if (strcmp(cmd_topic, CFG_TOPIC_RES) == 0)
            {
                (void)OTA_NetHandleRes(cmd_topic, cmd_payload, (uint16_t)strlen(cmd_payload));
            }
            else if (strcmp(cmd_topic, CFG_TOPIC_OTA) == 0)
            {
                (void)OTA_NetHandle(cmd_topic, cmd_payload, (uint16_t)strlen(cmd_payload));
            }
            else
            {
                cloud_on_cmd(cmd_payload);
            }
        }

        /* ESP 在 OTA/发射中可能掉线；不检查的话 g_cloud.state 会一直
         * 停在 ONLINE，屏幕显示“假在线”，实际已经收不到任何消息。 */
        if ((ESP_GetState() == ESP_ST_ERROR) || (ESP_GetState() == ESP_ST_OFF))
        {
            g_cloud.state = CLOUD_ERROR;
            g_cloud.err_cnt++;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        /* 在线：上报 */
        if ((now - last_pub) >= CFG_PUB_PERIOD_MS)
        {
            last_pub = now;

            /* OTA 期间不要发遥测：ESP_TcpSend 会 ring_flush()，可能把刚到的 DATA 丢掉 */
            if (OTA_IsBusy() == 0U)
            {
                (void)snprintf(json, sizeof(json),
                               "{\"spd\":%u,\"rpm\":%u,\"tmp\":%d,\"mode\":%u}",
                               (unsigned)g_vehicle.speed,
                               (unsigned)g_vehicle.rpm,
                               (int)g_vehicle.temp,
                               (unsigned)APP_IsManual());

                if (MQTT_Publish(CFG_TOPIC_PUB, json)) g_cloud.tx_cnt++;
                else
                {
                    g_cloud.err_cnt++;
                    g_cloud.state = CLOUD_ERROR;
                }
            }
        }

        /* 在线：心跳 */
        if ((now - last_ping) >= CFG_PING_PERIOD_MS)
        {
            last_ping = now;
            if (OTA_IsBusy() == 0U) (void)MQTT_Ping();
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/*==============================================================================
 * 4. 启动
 *============================================================================*/
void Cloud_Start(void)
{
    g_cloud.state = CLOUD_OFF;
    g_cloud.tx_cnt = 0U;
    g_cloud.err_cnt = 0U;
    g_cloud.err[0] = 0;

    (void)xTaskCreate(cloud_task, "CLOUD", 768, NULL, 2, NULL);
}
