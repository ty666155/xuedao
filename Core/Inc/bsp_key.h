/**
  ******************************************************************************
  * @file    bsp_key.h
  * @brief   板载按键驱动（3 个板载键 + 可选 WK，扫描 + 消抖 + 长按连发）
  *
  * 接法（新款 407ZGT6 原理图）：
  *   K0 = PE4   低电平有效（内部上拉）
  *   K1 = PE3   低电平有效
  *   K2 = PE2   低电平有效
  *   WK = PA0   高电平有效（J11 引出，板上没有独立 WK 按键时可不接）
  *
  * 若在你的板子上按了没反应：先看界面右下角 4 个按键指示灯是否亮，
  * 不亮就改 bsp_key.c 顶部的 4 组 PORT/PIN 宏。
  ******************************************************************************
  */
#ifndef BSP_KEY_H
#define BSP_KEY_H

#include "stm32f4xx_hal.h"
#include <stdint.h>

typedef enum
{
    BSP_KEY_K0 = 0,     /* PE4 */
    BSP_KEY_K1,         /* PE3 */
    BSP_KEY_K2,         /* PE2 */
    BSP_KEY_WK,         /* PA0 */
    BSP_KEY_NUM
} bsp_key_id_t;

/* 按键事件：返回 1..4 对应 K0/K1/K2/WK，0 表示无事件 */
#define BSP_KEY_EV_K0     1U
#define BSP_KEY_EV_K1     2U
#define BSP_KEY_EV_K2     3U
#define BSP_KEY_EV_WK     4U

void    BSP_Key_Init(void);

/* 每 5~10ms 调一次；按下、长按连发都会返回事件 */
uint8_t BSP_Key_Scan(void);

/* 当前是否按住（给界面指示灯用） */
uint8_t BSP_Key_IsDown(bsp_key_id_t key);

#endif /* BSP_KEY_H */
