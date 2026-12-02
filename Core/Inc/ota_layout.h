/**
  ******************************************************************************
  * @file    ota_layout.h
  * @brief   OTA 元数据/状态的公共定义（不依赖 HAL，Bootloader 也能用）
  *
  *  这个头文件只放"两边必须完全一致"的东西：
  *  魔数、状态码、ota_meta_t 布局。分区地址由各芯片自己的头文件定义。
  ******************************************************************************
  */
#ifndef __OTA_LAYOUT_H__
#define __OTA_LAYOUT_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#define OTA_MAGIC            0x4F544131U   /* 'OTA1' */

#define OTA_STATE_EMPTY      0U            /* 空片 / 从未升级 */
#define OTA_STATE_RECEIVING  1U            /* 正在接收（掉电后可续传） */
#define OTA_STATE_PENDING    2U            /* 已收齐校验通过，等 Bootloader 安装 */
#define OTA_STATE_INSTALLED  3U            /* 已安装 */
#define OTA_STATE_FAILED     4U            /* 下载区校验失败，放弃本次升级 */

/* 32 字节，必须是 4 字节对齐；Bootloader 按字读写 */
typedef struct
{
    uint32_t magic;       /* OTA_MAGIC */
    uint32_t seq;         /* 递增序号，两份副本取较大者 */
    uint16_t version;     /* 固件版本号 */
    uint16_t state;       /* OTA_STATE_xxx */
    uint32_t size;        /* 目标固件总字节数 */
    uint32_t crc32;       /* 目标固件 CRC32 */
    uint32_t progress;    /* 已成功写入下载区的字节数（续传用） */
    uint32_t fail_cnt;    /* 下载过程中掉电/失败的次数 */
    uint32_t reserved;
} ota_meta_t;

#ifdef __cplusplus
}
#endif

#endif /* __OTA_LAYOUT_H__ */
