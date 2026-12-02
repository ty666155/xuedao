/**
  ******************************************************************************
  * @file    res_store.h
  * @brief   资源/配置包存储（A/B 双槽 + 自动回滚）
  *
  *  占用 Slot B 的最后两个扇区：
  *     0x080C0000 128KB  资源槽 A（S10）
  *     0x080E0000 128KB  资源槽 B（S11）
  *
  *  固件镜像必须 <= 256KB（S8+S9）才不会碰到这两个扇区（当前 App 约 236KB）。
  *  OTA_Begin 里已经有保护：size 超过 256KB 直接拒绝。
  *
  *  槽内布局：
  *     +0x00  32B  hdr0（下载开始时写，state=RECEIVING）
  *     +0x20  32B  hdr1（下载完成、CRC 通过后写，state=READY）
  *     +0x40  ...  负载
  *
  *  回滚：上电时按 seq 从大到小扫描两个槽，第一个"头部有效 + 负载 CRC 对 +
  *  格式解析成功"的槽生效；解析失败就自动退到另一个槽。旧槽永远不覆盖。
  ******************************************************************************
  */
#ifndef __RES_STORE_H__
#define __RES_STORE_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

#define RES_SLOT_A_ADDR    0x080C0000U
#define RES_SLOT_B_ADDR    0x080E0000U
#define RES_SLOT_SIZE      0x20000U
#define RES_HDR_SIZE       0x40U
#define RES_MAX_PAYLOAD    (RES_SLOT_SIZE - RES_HDR_SIZE)

#define RES_OK             0
#define RES_ERR_PARAM     (-1)
#define RES_ERR_SEQ       (-2)
#define RES_ERR_SIZE      (-3)
#define RES_ERR_FLASH     (-4)
#define RES_ERR_CRC       (-5)
#define RES_ERR_STATE     (-6)

int      Res_Init(void);                 /* 扫描两槽、选出生效槽并解析 */
int      Res_Begin(uint32_t len, uint32_t crc, uint16_t version);
int      Res_Write(uint32_t off, const uint8_t *d, uint16_t n);
int      Res_Finish(void);
void     Res_Abort(void);

uint8_t  Res_IsBusy(void);
uint32_t Res_Written(void);
uint32_t Res_ActiveAddr(void);
uint32_t Res_Seq(void);
uint16_t Res_Version(void);
uint32_t Res_Len(void);
uint8_t  Res_Count(void);
const char *Res_Value(const char *key);

#ifdef __cplusplus
}
#endif

#endif /* __RES_STORE_H__ */
