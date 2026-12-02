/**
  ******************************************************************************
  * @file    boot_ota.h
  * @brief   Bootloader OTA 逻辑：元数据、搬运、串口救援
  ******************************************************************************
  */
#ifndef __BOOT_OTA_H__
#define __BOOT_OTA_H__

#include <stdint.h>
#include "ota_layout.h"

void              Boot_OtaInit(void);
const ota_meta_t *Boot_OtaMeta(void);
int               Boot_OtaInstall(void);

/* 串口救援：成功会直接复位，失败返回 0 让 main 继续等 */
int               Boot_OtaRescue(void);

#endif /* __BOOT_OTA_H__ */
