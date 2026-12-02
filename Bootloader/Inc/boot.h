/**
  ******************************************************************************
  * @file    boot.h
  * @brief   F407 Bootloader 的公共定义
  ******************************************************************************
  */
#ifndef __BOOT_H__
#define __BOOT_H__

#include "stm32f4xx.h"
#include "ota_layout.h"

#define BOOT_APP_ADDR        0x08010000U
#define BOOT_APP_SIZE        (448U * 1024U)

#define BOOT_SLOT_B_ADDR     0x08080000U
#define BOOT_SLOT_B_SIZE     (512U * 1024U)

#define BOOT_META0_ADDR      0x08008000U
#define BOOT_META1_ADDR      0x0800C000U

#define BOOT_META0_SECTOR    2U
#define BOOT_META1_SECTOR    3U

#define BOOT_APP_FIRST_SECTOR 4U
#define BOOT_APP_LAST_SECTOR  7U
#define BOOT_B_FIRST_SECTOR   8U
#define BOOT_B_LAST_SECTOR    11U

#define BOOT_OK              0
#define BOOT_ERR            (-1)

#endif /* __BOOT_H__ */
