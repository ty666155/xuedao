/**
  ******************************************************************************
  * @file    ota.h
  * @brief   OTA 升级模块（应用侧）—— 分区表、元数据、对外接口
  *
  *  分区（STM32F407ZGT6，1MB Flash）：
  *     0x08000000  32KB   Bootloader        (S0-S1)
  *     0x08008000  16KB   元数据副本 0        (S2)
  *     0x0800C000  16KB   元数据副本 1        (S3)
  *     0x08010000 448KB   运行区 Slot A      (S4-S7)
  *     0x08080000 512KB   下载区 Slot B      (S8-S11)
  *
  *  应用链接地址必须是 0x08010000，并且启动时把 SCB->VTOR 设成 0x08010000。
  ******************************************************************************
  */

#ifndef __OTA_H__
#define __OTA_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"
#include "ota_layout.h"

/* ---------------- 分区 ---------------- */
#define OTA_SLOT_A_ADDR      0x08010000U
#define OTA_SLOT_A_SIZE      (448U * 1024U)

#define OTA_SLOT_B_ADDR      0x08080000U
#define OTA_SLOT_B_SIZE      (512U * 1024U)
/* S10/S11（0x080C0000 起）留给资源包，固件镜像必须留在 S8+S9 之内 */
#define OTA_FW_MAX_SIZE      (256U * 1024U)

#define OTA_META0_ADDR       0x08008000U
#define OTA_META1_ADDR       0x0800C000U

/* ---------------- 返回值 ---------------- */
#define OTA_OK               0
#define OTA_ERR_PARAM       (-1)   /* 参数非法 */
#define OTA_ERR_SEQ         (-2)   /* 偏移不连续，必须从头顺序写 */
#define OTA_ERR_SIZE        (-3)   /* 超出下载区容量或总长度 */
#define OTA_ERR_FLASH       (-4)   /* 擦除/写入失败 */
#define OTA_ERR_CRC         (-5)   /* 校验失败 */
#define OTA_ERR_STATE       (-6)   /* 状态机不允许该操作 */
#define OTA_ERR_POWER       (-7)   /* 检测到掉电，拒绝继续写 Flash */

/* ---------------- 接口 ---------------- */
uint32_t OTA_Crc32(const uint8_t *p, uint32_t len);

void     OTA_Init(void);

/* 开启 PVD 低压检测（2.9V）。不产生中断，只在 OTA_Write 里轮询。 */
void     OTA_EnableBrownout(void);

int      OTA_Begin(uint32_t size, uint32_t crc32, uint16_t version);
int      OTA_Write(uint32_t offset, const uint8_t *data, uint16_t len);
int      OTA_Finish(void);
void     OTA_Abort(void);

const ota_meta_t *OTA_GetMeta(void);
uint32_t OTA_GetResume(void);          /* 可续传的偏移，0 = 从头开始 */
uint32_t OTA_GetWritten(void);         /* 本次已写入的字节数 */
uint8_t  OTA_IsBusy(void);
uint8_t  OTA_PowerFailed(void);

void     OTA_Reboot(uint32_t delay_ms);

#ifdef __cplusplus
}
#endif

#endif /* __OTA_H__ */
