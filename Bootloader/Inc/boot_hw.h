/**
  ******************************************************************************
  * @file    boot_hw.h
  * @brief   Bootloader 硬件层：时钟、串口、Flash、跳转
  ******************************************************************************
  */
#ifndef __BOOT_HW_H__
#define __BOOT_HW_H__

#include <stdint.h>

void     Boot_HwInit(void);
uint32_t Boot_Millis(void);
void     Boot_DelayMs(uint32_t ms);

void     Boot_UartPutc(char c);
void     Boot_UartPuts(const char *s);
int      Boot_UartGetc(uint32_t timeout_ms);
int      Boot_UartGetLine(char *buf, uint16_t max, uint32_t timeout_ms);

uint32_t Boot_Crc32Update(uint32_t crc, const uint8_t *p, uint32_t len);
uint32_t Boot_Crc32Flash(uint32_t addr, uint32_t len);

void     Boot_FlashUnlock(void);
void     Boot_FlashLock(void);
int      Boot_FlashEraseSector(uint32_t sector);
int      Boot_FlashProgramWord(uint32_t addr, uint32_t val);

int      Boot_AppValid(uint32_t addr);
void     Boot_JumpToApp(uint32_t addr);

#endif /* __BOOT_HW_H__ */
