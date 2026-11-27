/**
 ******************************************************************************
 * @file    lv_port_disp.h
 * @brief   LVGL 8.3 显示接口（STM32F407 移植版）
 * @note    对应指导书第 6 章。本文件已按 LVGL 8.3 API 写好，无需再改 #if 0。
 ******************************************************************************
 */
#ifndef LV_PORT_DISP_H
#define LV_PORT_DISP_H

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"

/**
 * @brief  注册 LVGL 显示设备
 * @note   调用顺序必须是：BSP_LCD_Init() → lv_init() → lv_port_disp_init()
 */
void lv_port_disp_init(void);

#ifdef __cplusplus
}
#endif

#endif /* LV_PORT_DISP_H */
