/**
  ******************************************************************************
  * @file    can.h
  * @brief   This file contains all the function prototypes for
  *          the can.c file
  ******************************************************************************
  * @attention
  *
  * <h2><center>&copy; Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.</center></h2>
  *
  * This software component is licensed by ST under Ultimate Liberty license
  * SLA0044, the "License"; You may not use this file except in compliance with
  * the License. You may obtain a copy of the License at:
  *                             www.st.com/SLA0044
  *
  ******************************************************************************
  */
/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __CAN_H__
#define __CAN_H__

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

extern CAN_HandleTypeDef hcan1;

/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

void MX_CAN1_Init(void);

/* USER CODE BEGIN Prototypes */

/* USER CODE END Prototypes */

#ifdef __cplusplus
}
#endif


/* ===== 应用层接口（手工追加） ===== */
typedef struct
{
    volatile uint16_t speed;       /* km/h   */
    volatile uint16_t rpm;         /* r/min  */
    volatile int16_t  temp;        /* 摄氏度 */
    volatile uint8_t  keys;        /* 按键位图 */
    volatile uint32_t rx_200;
    volatile uint32_t rx_201;
    volatile uint32_t err_cnt;
    volatile uint32_t last_tick;
} VehicleData_t;

extern VehicleData_t g_vehicle;

void CAN_AppInit(void);

/* 1 = accept 0x200 data, 0 = manual mode ignores it */
void CAN_SetAppRx(uint8_t en);

/* 上电扫描 CAN1 引脚（PA11/PA12 还是 PB8/PB9），结果从 USART1 打印并返回 */
uint8_t CAN_PinScan(void);

/* 串口调试 CAN：1=每秒在 USART1(115200) 打印 CAN 状态，并每 3 秒发一帧测试 */
#define CAN_DEBUG_SERIAL    1
void CAN_DebugTick(void);

#endif /* __CAN_H__ */

/************************ (C) COPYRIGHT STMicroelectronics *****END OF FILE****/
