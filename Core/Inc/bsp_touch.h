/**
 ******************************************************************************
 * @file    bsp_touch.h
 * @brief   XPT2046 电阻触摸驱动（软件 SPI），输出屏幕坐标
 *
 * 接线（34pin LCD 座，与正点原子 Explorer / 普中-麒麟 F407 一致）：
 *   T_CS   = PC13
 *   T_SCK  = PB0
 *   T_MISO = PB2
 *   T_MOSI = PF11
 *   T_PEN  = PB1（低电平 = 按下）
 *
 * 坐标：BSP_Touch_IsPressed() 直接返回 320x240 的屏幕坐标，
 *       所以 lvgl_app_config.h 里 TOUCH_RAW_W/H 要与屏幕分辨率相同。
 ******************************************************************************
 */
#ifndef BSP_TOUCH_H
#define BSP_TOUCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void BSP_Touch_Init(void);

/* 返回 1 = 按下，(x,y) 为屏幕坐标；0 = 未按下（不改写 x/y） */
uint8_t BSP_Touch_IsPressed(uint16_t *x, uint16_t *y);

/* 调试用：读最近一次原始 ADC 值（0..4095） */
void BSP_Touch_ReadRaw(uint16_t *rx, uint16_t *ry);

/* 调试计数器（可用 J-Link 直接读） */
extern volatile uint32_t g_touch_pen_cnt;    /* PEN 检测到按下的次数 */
extern volatile uint32_t g_touch_ok_cnt;     /* 成功读出坐标的次数 */
extern volatile uint16_t g_touch_raw_x;
extern volatile uint16_t g_touch_raw_y;

#ifdef __cplusplus
}
#endif

#endif /* BSP_TOUCH_H */
