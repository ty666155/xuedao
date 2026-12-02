/**
  ******************************************************************************
  * @file    bsp_beep.h
  * @brief   蜂鸣器驱动（默认关闭；新款板 PB8 已作 CAN_RX，不能用 PB8）
  *
  * 报警用非阻塞节拍：200ms 响 / 800ms 停，由 BSP_Beep_Task() 推进。
  * 板上没有蜂鸣器时保持 bsp_beep.c 里的 BSP_BEEP_ENABLE=0，避免和 CAN 抢 PB8。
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
