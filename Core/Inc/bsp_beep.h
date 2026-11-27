/**
  ******************************************************************************
  * @file    bsp_beep.h
  * @brief   蜂鸣器驱动（PB8，NPN 驱动，高电平响）
  *
  * 报警用非阻塞节拍：200ms 响 / 800ms 停，由 BSP_Beep_Task() 推进。
  * 上电会响两声做自检——如果没声音，说明引脚不是 PB8，改 bsp_beep.c 顶部宏。
  ******************************************************************************
  */
#ifndef BSP_BEEP_H
#define BSP_BEEP_H

#include <stdint.h>

void BSP_Beep_Init(void);
void BSP_Beep_Set(uint8_t on);          /* 立即开/关 */
void BSP_Beep_Pattern(uint8_t enable);  /* 1=进入报警节拍，0=停 */
void BSP_Beep_Task(void);               /* 5~10ms 调一次 */

#endif /* BSP_BEEP_H */
