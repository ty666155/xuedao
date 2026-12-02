/**
 ******************************************************************************
 * @file    lv_port_indev.h
 * @brief   LVGL 8.3 输入设备接口（触摸屏）
 * @note    对应指导书第 7 章。
 ******************************************************************************
 */
#ifndef LV_PORT_INDEV_H
#define LV_PORT_INDEV_H

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"

/**
 * @brief  注册 LVGL 触摸输入设备
 * @note   调用顺序：BSP_Touch_Init() → lv_init() → lv_port_indev_init()
 */
void lv_port_indev_init(void);

#ifdef __cplusplus
}
#endif

#endif /* LV_PORT_INDEV_H */
