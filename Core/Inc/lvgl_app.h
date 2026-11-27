/**
 ******************************************************************************
 * @file    lvgl_app.h
 * @brief   LVGL 裸机集成（无 RTOS 版本）
 * @note    main.c 里这样用：
 *              lvgl_app_init();                  // 外设初始化之后
 *              while (1) { lvgl_app_handler(); HAL_Delay(5); }
 ******************************************************************************
 */
#ifndef LVGL_APP_H
#define LVGL_APP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  初始化 LCD、触摸、LVGL 内核，并加载 SquareLine 生成的界面
 */
void lvgl_app_start(void);

/**
 * @brief  直接初始化（不建任务时使用）
 */
void lvgl_app_init(void);

/**
 * @brief  LVGL 周期任务，建议 5ms 调用一次
 */
void lvgl_app_handler(void);

/* 当前是否手动模式（1=手动，0=仿真），给云端上报用 */
uint8_t APP_IsManual(void);

#ifdef __cplusplus
}
#endif

#endif /* LVGL_APP_H */
