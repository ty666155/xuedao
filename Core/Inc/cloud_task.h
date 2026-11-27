/**
  ******************************************************************************
  * @file    cloud_task.h
  * @brief   云端任务：WiFi -> TCP -> MQTT，定时上报 + 接收命令
  ******************************************************************************
  */
#ifndef CLOUD_TASK_H
#define CLOUD_TASK_H

#include <stdint.h>

typedef enum
{
    CLOUD_OFF = 0,
    CLOUD_CONNECTING,
    CLOUD_ONLINE,
    CLOUD_ERROR
} cloud_state_t;

typedef struct
{
    volatile uint8_t  state;
    volatile uint32_t tx_cnt;
    volatile uint32_t err_cnt;
    char err[28];
} cloud_status_t;

extern cloud_status_t g_cloud;

void   Cloud_Start(void);
const char *Cloud_StateName(void);

/* UI 任务取用：返回 -1 无请求，0 = 切仿真，1 = 切手动 */
int8_t Cloud_TakeModeRequest(void);

#endif /* CLOUD_TASK_H */
