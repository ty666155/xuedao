/**
 ******************************************************************************
 * @file    spi.h
 * @brief   SPI1 + W25Q128 外部 Flash 接口
 ******************************************************************************
 */
#ifndef __SPI_H__
#define __SPI_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/* W25Q128 容量：16 MB */
#define W25Q_SECTOR_SIZE      4096U
#define W25Q_PAGE_SIZE        256U
#define W25Q_FLASH_SIZE       (16U * 1024U * 1024U)

/* 返回值 */
#define W25Q_OK               0
#define W25Q_ERR              1

void     SPI1_Init(void);
uint8_t  SPI1_Transfer(uint8_t tx);

uint32_t W25Q_ReadID(void);          /* 正常应返回 0x00EF4018 */
uint8_t  W25Q_IsPresent(void);       /* 1 = 存在 */
int      W25Q_Read(uint32_t addr, uint8_t *buf, uint32_t len);
int      W25Q_PageProgram(uint32_t addr, const uint8_t *buf, uint32_t len);
int      W25Q_SectorErase(uint32_t addr);

#ifdef __cplusplus
}
#endif

#endif /* __SPI_H__ */
