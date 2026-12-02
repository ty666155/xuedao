/**
  ******************************************************************************
  * @file    bsp_lcd.h
  * @brief   ILI9341 TFT LCD 驱动（FSMC 16 位并口，NE4 + A6）
  *
  * 本驱动按 D:\led原码\20260707_PORTRAIT_LCD_TOUCH_TEST\BSP\bsp_lcd.c 的
  * 已验证实现移植；引脚已按新款 407ZGT6 原理图（J6）核对，只做了三处适配：
  *   1. 时钟 84MHz（参考工程 168MHz），FSMC 时序按 HCLK 周期配置，只会更慢更稳
  *   2. 增加 RS 接法探测（A6 为主，兼容 A10 模块）
  *   3. 延时里喂 IWDG，并增加上电四色自检
  *
  * 硬件连接（新款 407ZGT6 原理图 J6）：
  *   CS    = PG12 (FSMC_NE4)   基地址 0x6C000000
  *   RS    = PF12 (FSMC_A6)    命令 0x6C00007E / 数据 0x6C000080
  *   WR    = PD5  (FSMC_NWE)
  *   RD    = PD4  (FSMC_NOE)
  *   D0..D15 = PD14 PD15 PD0 PD1 PE7..PE15 PD8 PD9 PD10
  *   RESET = PC0（推挽输出，低有效）
  *   背光  = 硬件常亮（LCD_BL 跳线接 3.3V）
  *
  * ★ 白屏/花屏排查顺序：
  *   1) 串口是否打印 LCD ID = 0x9341；0xFFFFFF 说明 RS 或时序不对
  *   2) BSP_LCD_BOOT_TEST=1 时看是否依次出现 红 绿 蓝 白
  *   3) 红蓝互换 -> 改 bsp_lcd.c 的 LCD_MADCTL 表（BGR 位）
  ******************************************************************************
  */
#ifndef BSP_LCD_H
#define BSP_LCD_H

#include "stm32f4xx_hal.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 屏幕参数
 *============================================================================*/
/* 方向：0 = 竖屏 240x320，1 = 横屏 320x240（仪表盘用 1）
 * 必须与 lvgl_app_config.h 的 MY_SCREEN_W / MY_SCREEN_H 一致 */
#define BSP_LCD_ROTATION        1

#if (BSP_LCD_ROTATION == 1) || (BSP_LCD_ROTATION == 3)
#define BSP_LCD_WIDTH           320
#define BSP_LCD_HEIGHT          240
#else
#define BSP_LCD_WIDTH           240
#define BSP_LCD_HEIGHT          320
#endif

/* RS 接法：0 = A6（默认，参考工程实测），1 = A10，2 = 上电自动识别 */
#define BSP_LCD_RS_MODE         0

/* 上电自检：红/绿/蓝/白 各 150ms，用来确认 FSMC 总线通了
 * 点亮调试阶段建议 1，量产改 0 */
#define BSP_LCD_BOOT_TEST       1

/* USART1 打印初始化日志 */
#define BSP_LCD_DEBUG_UART      1

/*==============================================================================
 * 接口
 *============================================================================*/
void BSP_LCD_Init(void);

/* 设置光标（不开窗口，仅用于整屏连续写） */
void BSP_LCD_SetCursor(uint16_t x, uint16_t y);

/* 设置显示窗口（闭区间，坐标均为 0 基） */
void BSP_LCD_SetWindow(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2);

/* 区域填充：color 数组长度 = (x2-x1+1)*(y2-y1+1)，行优先 RGB565
 * 这是 LVGL 刷屏的主力函数 */
void BSP_LCD_ColorFill(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2,
                       const uint16_t *color);

/* 兼容旧名字（lv_port_disp.c 用） */
void BSP_LCD_FillRect(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2,
                      const uint16_t *color);

/* 整屏刷单色 */
void BSP_LCD_Clear(uint16_t color);

/* 实心矩形（纯色） */
void BSP_LCD_Fill(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color);

void BSP_LCD_DrawPoint(uint16_t x, uint16_t y, uint16_t color);

void BSP_LCD_DisplayOn(void);
void BSP_LCD_DisplayOff(void);

/* 切换横竖屏（0 = 竖屏 240x320，1 = 横屏 320x240） */
void BSP_LCD_DisplayDir(uint8_t dir);

/* 读屏 ID（ILI9341 = 0x009341；0xFFFFFFFF = 没读到） */
uint32_t BSP_LCD_ReadID(void);

/* 实际使用的 RS 偏移（0x7E = A6，0x7FE = A10） */
uint32_t BSP_LCD_GetRsOffset(void);

void BSP_LCD_Backlight(uint8_t on);

#ifdef __cplusplus
}
#endif

#endif /* BSP_LCD_H */
