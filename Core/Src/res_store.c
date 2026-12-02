/**
  ******************************************************************************
  * @file    res_store.c
  * @brief   资源/配置包存储实现（A/B 双槽 + 自动回滚）
  ******************************************************************************
  */
#include "res_store.h"
#include "ota.h"
#include "iwdg.h"
#include <string.h>

#define RES_MAGIC          0x52533031U   /* 'RS01' */
#define RES_ST_RECEIVING   1U
#define RES_ST_READY       2U
#define RES_PAYLOAD_OFF    RES_HDR_SIZE
#define RES_MAX_ENTRY      16U
#define RES_KEY_LEN        16U
#define RES_VAL_LEN        32U

typedef struct
{
    uint32_t magic;
    uint32_t seq;
    uint16_t version;
    uint16_t state;
    uint32_t len;
    uint32_t crc;
    uint32_t hdr_crc;      /* 前 24 字节的 CRC */
    uint32_t reserved;
} res_hdr_t;

typedef struct
{
    char key[RES_KEY_LEN + 1U];
    char val[RES_VAL_LEN + 1U];
} res_kv_t;

static res_kv_t  s_kv[RES_MAX_ENTRY];
static uint8_t   s_kv_cnt;

static uint32_t  s_active;      /* 当前生效槽基址，0 = 没有 */
static uint32_t  s_seq;         /* 生效槽的 seq */
static uint16_t  s_ver;
static uint32_t  s_len;

static uint8_t   s_busy;
static uint32_t  s_base;        /* 本次下载的目标槽 */
static uint32_t  s_dl_len;
static uint32_t  s_dl_crc;
static uint32_t  s_dl_seq;
static uint16_t  s_dl_ver;
static uint32_t  s_written;
static uint32_t  s_addr;        /* 下一个编程地址 */
static uint8_t   s_stage[4];
static uint8_t   s_stage_len;

/*==============================================================================
 * Flash 底层
 *============================================================================*/
/* F407 扇区不连续：S0-S3 是 16KB，S4 是 64KB，S5-S11 是 128KB。
 * 用除法硬算会算错扇区号（会把 Slot A 里的代码擦掉），必须查表。 */
static uint32_t res_sector_of(uint32_t addr)
{
    uint32_t off = addr - 0x08000000U;

    if (off < 0x10000U)  return off / 0x4000U;              /* S0-S3 */
    if (off < 0x20000U)  return 4U;                          /* S4   */
    return 5U + (off - 0x20000U) / 0x20000U;                 /* S5-S11 */
}

static int res_erase(uint32_t addr)
{
    FLASH_EraseInitTypeDef e;
    uint32_t err = 0U;

    IWDG_Feed();
    HAL_FLASH_Unlock();
    e.TypeErase    = FLASH_TYPEERASE_SECTORS;
    e.Banks        = FLASH_BANK_1;
    e.Sector       = res_sector_of(addr);
    e.NbSectors    = 1U;
    e.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    if (HAL_FLASHEx_Erase(&e, &err) != HAL_OK)
    {
        HAL_FLASH_Lock();
        return RES_ERR_FLASH;
    }
    HAL_FLASH_Lock();
    IWDG_Feed();
    return RES_OK;
}

static int res_prog(uint32_t addr, const void *buf, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t i;
    uint32_t v;
    uint8_t  pad[4];

    if ((len & 3U) != 0U) return RES_ERR_PARAM;

    HAL_FLASH_Unlock();
    for (i = 0U; i < len; i += 4U)
    {
        pad[0] = p[i];
        pad[1] = p[i + 1U];
        pad[2] = p[i + 2U];
        pad[3] = p[i + 3U];
        v = (uint32_t)pad[0] | ((uint32_t)pad[1] << 8) |
            ((uint32_t)pad[2] << 16) | ((uint32_t)pad[3] << 24);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + i, v) != HAL_OK)
        {
            HAL_FLASH_Lock();
            return RES_ERR_FLASH;
        }
    }
    HAL_FLASH_Lock();
    return RES_OK;
}

static int res_flush_stage(void)
{
    int r;

    if (s_stage_len == 0U) return RES_OK;
    while (s_stage_len < 4U) s_stage[s_stage_len++] = 0xFFU;
    r = res_prog(s_addr, s_stage, 4U);
    if (r == RES_OK)
    {
        s_addr += 4U;
        s_stage_len = 0U;
    }
    return r;
}

/*==============================================================================
 * 头部读写
 *============================================================================*/
static uint32_t res_hdr_crc(const res_hdr_t *h)
{
    return OTA_Crc32((const uint8_t *)h, 24U);
}

static int res_write_hdr(uint32_t base, uint32_t off, uint16_t state, uint16_t ver)
{
    res_hdr_t h;

    memset(&h, 0, sizeof(h));
    h.magic   = RES_MAGIC;
    h.seq     = s_dl_seq;
    h.version = ver;
    h.state   = state;
    h.len     = s_dl_len;
    h.crc     = s_dl_crc;
    h.hdr_crc = res_hdr_crc(&h);

    return res_prog(base + off, &h, sizeof(h));
}

/* 读槽头：返回 1 = 有效且 READY */
static uint8_t res_read_hdr(uint32_t base, res_hdr_t *h)
{
    const res_hdr_t *p = (const res_hdr_t *)(base + 0x20U);   /* hdr1 = 完成标记 */

    memcpy(h, p, sizeof(*h));
    if (h->magic != RES_MAGIC) return 0U;
    if (h->hdr_crc != res_hdr_crc((const res_hdr_t *)h)) return 0U;
    if (h->state != RES_ST_READY) return 0U;
    if (h->len == 0U || h->len > RES_MAX_PAYLOAD) return 0U;
    if (OTA_Crc32((const uint8_t *)(base + RES_PAYLOAD_OFF), h->len) != h->crc) return 0U;
    return 1U;
}

/*==============================================================================
 * 负载解析（"RPK1" 容器）
 *============================================================================*/
static int res_parse(uint32_t base, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)(base + RES_PAYLOAD_OFF);
    uint16_t cnt;
    uint16_t i;
    uint32_t off = 8U;

    if (len < 8U) return RES_ERR_PARAM;
    if ((p[0] != 'R') || (p[1] != 'P') || (p[2] != 'K') || (p[3] != '1')) return RES_ERR_PARAM;

    cnt = (uint16_t)((uint16_t)p[4] | ((uint16_t)p[5] << 8));
    if (cnt > RES_MAX_ENTRY) return RES_ERR_PARAM;

    s_kv_cnt = 0U;
    for (i = 0U; i < cnt; i++)
    {
        uint16_t vl;

        if ((off + RES_KEY_LEN + 2U) > len) return RES_ERR_PARAM;
        memcpy(s_kv[s_kv_cnt].key, &p[off], RES_KEY_LEN);
        s_kv[s_kv_cnt].key[RES_KEY_LEN] = 0;
        off += RES_KEY_LEN;

        vl = (uint16_t)((uint16_t)p[off] | ((uint16_t)p[off + 1U] << 8));
        off += 2U;
        if ((vl > RES_VAL_LEN) || ((off + vl) > len)) return RES_ERR_PARAM;

        memcpy(s_kv[s_kv_cnt].val, &p[off], vl);
        s_kv[s_kv_cnt].val[vl] = 0;
        off += vl;

        s_kv_cnt++;
    }
    return RES_OK;
}

static void res_reset_defaults(void)
{
    s_kv_cnt = 0U;
    s_active = 0U;
    s_seq    = 0U;
    s_ver    = 0U;
    s_len    = 0U;
}

/* 尝试让某个槽生效：1 = 成功 */
static uint8_t res_activate(uint32_t base, const res_hdr_t *h)
{
    if (res_parse(base, h->len) != RES_OK) return 0U;

    s_active = base;
    s_seq    = h->seq;
    s_ver    = h->version;
    s_len    = h->len;
    return 1U;
}

/*==============================================================================
 * 对外接口
 *============================================================================*/
int Res_Init(void)
{
    res_hdr_t ha;
    res_hdr_t hb;
    uint8_t    va = res_read_hdr(RES_SLOT_A_ADDR, &ha);
    uint8_t    vb = res_read_hdr(RES_SLOT_B_ADDR, &hb);
    uint8_t    first_ok;

    res_reset_defaults();
    s_busy = 0U;

    /* 新的先试，失败自动退到旧的 —— 这就是回滚 */
    if (va && vb) first_ok = (ha.seq >= hb.seq) ? 1U : 0U;
    else          first_ok = va ? 1U : 0U;

    if (first_ok == 1U)
    {
        if (res_activate(RES_SLOT_A_ADDR, &ha)) return RES_OK;
        if (vb && res_activate(RES_SLOT_B_ADDR, &hb)) return RES_OK;
    }
    else
    {
        if (res_activate(RES_SLOT_B_ADDR, &hb)) return RES_OK;
        if (va && res_activate(RES_SLOT_A_ADDR, &ha)) return RES_OK;
    }

    res_reset_defaults();
    return RES_ERR_STATE;
}

int Res_Begin(uint32_t len, uint32_t crc, uint16_t version)
{
    int r;

    if (s_busy)                  return RES_ERR_STATE;
    if (len == 0U)               return RES_ERR_PARAM;
    if (len > RES_MAX_PAYLOAD)   return RES_ERR_SIZE;

    /* 目标槽：永远不选当前生效的那个，旧包留着以便回滚 */
    s_base = (s_active == RES_SLOT_A_ADDR) ? RES_SLOT_B_ADDR : RES_SLOT_A_ADDR;

    r = res_erase(s_base);
    if (r != RES_OK) return r;

    s_dl_len    = len;
    s_dl_crc    = crc;
    s_dl_ver    = version;
    s_dl_seq    = s_seq + 1U;
    s_written   = 0U;
    s_addr      = s_base + RES_PAYLOAD_OFF;
    s_stage_len = 0U;

    r = res_write_hdr(s_base, 0x00U, RES_ST_RECEIVING, version);
    if (r != RES_OK) return r;

    s_busy = 1U;
    return RES_OK;
}

int Res_Write(uint32_t off, const uint8_t *d, uint16_t n)
{
    uint16_t i;

    if (s_busy == 0U)              return RES_ERR_STATE;
    if (d == NULL)                 return RES_ERR_PARAM;
    if (off != s_written)          return RES_ERR_SEQ;
    if ((off + n) > s_dl_len)      return RES_ERR_SIZE;

    for (i = 0U; i < n; i++)
    {
        s_stage[s_stage_len++] = d[i];
        if (s_stage_len == 4U)
        {
            int r = res_flush_stage();
            if (r != RES_OK) return r;
        }
    }
    s_written += n;
    return RES_OK;
}

int Res_Finish(void)
{
    uint32_t crc;
    int      r;

    if (s_busy == 0U)         return RES_ERR_STATE;
    if (s_written != s_dl_len) return RES_ERR_SIZE;

    r = res_flush_stage();
    if (r != RES_OK) return r;

    crc = OTA_Crc32((const uint8_t *)(s_base + RES_PAYLOAD_OFF), s_dl_len);
    if (crc != s_dl_crc) return RES_ERR_CRC;

    /* 先真正生效一次；解析不过就什么也不改，旧包继续用（回滚） */
    if (res_parse(s_base, s_dl_len) != RES_OK)
    {
        s_busy = 0U;
        return RES_ERR_PARAM;
    }

    r = res_write_hdr(s_base, 0x20U, RES_ST_READY, s_dl_ver);
    if (r != RES_OK) { s_busy = 0U; return r; }

    s_active = s_base;
    s_seq    = s_dl_seq;
    s_ver    = s_dl_ver;
    s_len    = s_dl_len;
    s_busy   = 0U;
    return RES_OK;
}

void Res_Abort(void)
{
    s_busy = 0U;
}

uint8_t  Res_IsBusy(void)   { return s_busy; }
uint32_t Res_Written(void)  { return s_written; }
uint32_t Res_ActiveAddr(void) { return s_active; }
uint32_t Res_Seq(void)      { return s_seq; }
uint16_t Res_Version(void)  { return s_ver; }
uint32_t Res_Len(void)      { return s_len; }
uint8_t  Res_Count(void)    { return s_kv_cnt; }

const char *Res_Value(const char *key)
{
    uint8_t i;

    for (i = 0U; i < s_kv_cnt; i++)
    {
        if (strcmp(s_kv[i].key, key) == 0) return s_kv[i].val;
    }
    return NULL;
}
