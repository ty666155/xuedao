/**
  ******************************************************************************
  * @file    ota.c
  * @brief   OTA 升级模块（应用侧实现）
  *
  *  职责边界：
  *     本模块只负责"把收到的固件写到下载区 Slot B + 校验 + 写元数据"。
  *     真正把 Slot B 搬进 Slot A 并跳转，是 Bootloader 的事。
  *
  *  掉电保护三件事：
  *     1. PVD 低压检测：电压跌到 2.9V 以下就拒绝继续写 Flash
  *     2. 断点续传：每写 16KB 把 progress 落到元数据，掉电重启后从断点继续
  *     3. 掉电计数：开机发现上次停在 RECEIVING 且已有进度，fail_cnt 加一
  *
  *  注意：F4 的 Flash 在编程前必须先 Unlock，擦除函数内部会 Lock。
  *       所以本文件把"擦除"和"编程"严格分开：先 ota_prepare() 擦够，
  *       再统一 Unlock -> 连续编程 -> Lock，避免擦除后忘了重新 Unlock。
  ******************************************************************************
  */

#include "ota.h"
#include "iwdg.h"

#define OTA_SECTOR_SIZE       0x20000U        /* 128KB，S4~S11 每扇区大小 */
#define OTA_SLOT_B_FIRST_SEC  8U              /* Slot B 起始扇区号 */
#define OTA_CHECKPOINT_SIZE   (16U * 1024U)   /* 每写 16KB 落一次断点 */

#if (OTA_SLOT_B_SIZE % OTA_SECTOR_SIZE) != 0
#error "OTA_SLOT_B_SIZE must be a multiple of 128KB"
#endif

static ota_meta_t s_meta;
static uint8_t    s_meta_idx;      /* 当前有效副本：0 或 1 */

static uint32_t   s_size;
static uint32_t   s_expect_crc;
static uint16_t   s_version;
static uint32_t   s_written;       /* 已接收字节数 */
static uint32_t   s_prog_addr;     /* 下一个要写的地址 */
static uint32_t   s_erased_end;    /* 已擦除到的地址上限（不含） */
static uint32_t   s_checkpoint;    /* 上次落断点时的 s_written */
static uint8_t    s_stage[4];
static uint8_t    s_stage_len;
static uint8_t    s_busy;
static uint8_t    s_pwr_en;        /* PVD 是否已使能 */
static volatile uint8_t s_pwr_fail;

/*==============================================================================
 * CRC32（多项式 0xEDB88320，初值/异或均 0xFFFFFFFF）—— 与 python zlib.crc32 一致
 *============================================================================*/
uint32_t OTA_Crc32(const uint8_t *p, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t i, b;

    for (i = 0U; i < len; i++)
    {
        crc ^= (uint32_t)p[i];
        for (b = 0U; b < 8U; b++)
        {
            if ((crc & 1U) != 0U) crc = (crc >> 1) ^ 0xEDB88320U;
            else                  crc = (crc >> 1);
        }
    }
    return ~crc;
}

static uint32_t ota_flash_crc(uint32_t addr, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t i, b;
    uint8_t  v;

    for (i = 0U; i < len; i++)
    {
        v = *(volatile uint8_t *)(addr + i);
        crc ^= (uint32_t)v;
        for (b = 0U; b < 8U; b++)
        {
            if ((crc & 1U) != 0U) crc = (crc >> 1) ^ 0xEDB88320U;
            else                  crc = (crc >> 1);
        }
    }
    return ~crc;
}

/*==============================================================================
 * 掉电检测
 *============================================================================*/
void OTA_EnableBrownout(void)
{
    PWR_PVDTypeDef cfg;

    __HAL_RCC_PWR_CLK_ENABLE();

    cfg.PVDLevel = PWR_PVDLEVEL_7;      /* 门槛 2.9V，留够 Flash 写完的时间 */
    cfg.Mode     = PWR_PVD_MODE_NORMAL; /* 只置 PVDO 标志，不产生中断 */

    HAL_PWR_ConfigPVD(&cfg);
    HAL_PWR_EnablePVD();
    s_pwr_en = 1U;
}

/* 1 = 电压已跌到门槛以下 */
static uint8_t ota_power_low(void)
{
    if (s_pwr_en == 0U) return 0U;
    return (uint8_t)((PWR->CSR & PWR_CSR_PVDO) != 0U);
}

uint8_t OTA_PowerFailed(void)
{
    return s_pwr_fail;
}

/*==============================================================================
 * Flash 底层
 *============================================================================*/
static int ota_erase_sector(uint32_t sector)
{
    FLASH_EraseInitTypeDef e;
    uint32_t err = 0U;

    if (ota_power_low() != 0U) { s_pwr_fail = 1U; return OTA_ERR_POWER; }

    IWDG_Feed();                      /* 擦 128KB 要几百 ms，先喂狗 */

    HAL_FLASH_Unlock();
    e.TypeErase    = FLASH_TYPEERASE_SECTORS;
    e.Banks        = FLASH_BANK_1;
    e.Sector       = sector;
    e.NbSectors    = 1U;
    e.VoltageRange = FLASH_VOLTAGE_RANGE_3;

    if (HAL_FLASHEx_Erase(&e, &err) != HAL_OK)
    {
        HAL_FLASH_Lock();
        return OTA_ERR_FLASH;
    }
    HAL_FLASH_Lock();

    IWDG_Feed();
    return (err == 0xFFFFFFFFU) ? OTA_OK : OTA_ERR_FLASH;
}

static int ota_prog_word(uint32_t addr, uint32_t val)
{
    if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr, (uint64_t)val) != HAL_OK)
    {
        return OTA_ERR_FLASH;
    }
    return OTA_OK;
}

/* 保证 [addr, addr+len) 所在扇区都已擦除。
 * s_erased_end 一定停在扇区边界上，所以从它开始一块块向后擦即可。 */
static int ota_prepare(uint32_t addr, uint32_t len)
{
    uint32_t end = addr + len;
    uint32_t base;
    uint32_t sector;
    int r;

    if (end < addr) return OTA_ERR_PARAM;
    if (end > (OTA_SLOT_B_ADDR + OTA_SLOT_B_SIZE)) return OTA_ERR_SIZE;

    if (s_erased_end < OTA_SLOT_B_ADDR) s_erased_end = OTA_SLOT_B_ADDR;

    while (s_erased_end < end)
    {
        base   = s_erased_end;
        sector = OTA_SLOT_B_FIRST_SEC + ((base - OTA_SLOT_B_ADDR) / OTA_SECTOR_SIZE);

        r = ota_erase_sector(sector);
        if (r != OTA_OK) return r;

        s_erased_end = base + OTA_SECTOR_SIZE;
    }
    return OTA_OK;
}

/*==============================================================================
 * 元数据
 *============================================================================*/
static uint8_t ota_meta_valid(const ota_meta_t *m)
{
    return (uint8_t)((m->magic == OTA_MAGIC) &&
                     (m->state >= OTA_STATE_RECEIVING) &&
                     (m->state <= OTA_STATE_FAILED));
}

/* 写"另一份"副本（不擦当前有效的那份） */
static int ota_write_meta(const ota_meta_t *m)
{
    uint8_t  idx    = (uint8_t)((s_meta_idx == 0U) ? 1U : 0U);
    uint32_t addr   = (idx == 0U) ? OTA_META0_ADDR : OTA_META1_ADDR;
    uint32_t sector = (idx == 0U) ? FLASH_SECTOR_2 : FLASH_SECTOR_3;
    const uint32_t *w = (const uint32_t *)m;
    uint32_t i;
    int r;

    r = ota_erase_sector(sector);
    if (r != OTA_OK) return r;

    HAL_FLASH_Unlock();
    for (i = 0U; i < (sizeof(ota_meta_t) / 4U); i++)
    {
        if (ota_prog_word(addr + i * 4U, w[i]) != OTA_OK)
        {
            HAL_FLASH_Lock();
            return OTA_ERR_FLASH;
        }
    }
    HAL_FLASH_Lock();

    return OTA_OK;
}

/* 落一次元数据并把索引翻到新副本 */
static int ota_commit(const ota_meta_t *m)
{
    int r = ota_write_meta(m);

    if (r == OTA_OK)
    {
        s_meta     = *m;
        s_meta_idx = (uint8_t)((s_meta_idx == 0U) ? 1U : 0U);
    }
    return r;
}

const ota_meta_t *OTA_GetMeta(void)
{
    return &s_meta;
}

uint32_t OTA_GetResume(void)
{
    if (s_meta.state != OTA_STATE_RECEIVING) return 0U;
    if (s_meta.progress >= s_meta.size)      return 0U;
    return s_meta.progress;
}

uint32_t OTA_GetWritten(void)
{
    return s_written;
}

uint8_t OTA_IsBusy(void)
{
    return s_busy;
}

/*==============================================================================
 * 对外接口
 *============================================================================*/
void OTA_Init(void)
{
    const ota_meta_t *m0 = (const ota_meta_t *)OTA_META0_ADDR;
    const ota_meta_t *m1 = (const ota_meta_t *)OTA_META1_ADDR;
    uint8_t v0 = ota_meta_valid(m0);
    uint8_t v1 = ota_meta_valid(m1);

    s_busy      = 0U;
    s_pwr_fail  = 0U;
    s_stage_len = 0U;
    s_written   = 0U;
    s_prog_addr = OTA_SLOT_B_ADDR;
    s_erased_end = OTA_SLOT_B_ADDR;
    s_checkpoint = 0U;

    if ((v0 != 0U) && (v1 != 0U))
    {
        if (m1->seq >= m0->seq) { s_meta = *m1; s_meta_idx = 1U; }
        else                    { s_meta = *m0; s_meta_idx = 0U; }
    }
    else if (v1 != 0U) { s_meta = *m1; s_meta_idx = 1U; }
    else if (v0 != 0U) { s_meta = *m0; s_meta_idx = 0U; }
    else
    {
        s_meta.magic    = OTA_MAGIC;
        s_meta.seq      = 0U;
        s_meta.version  = 0U;
        s_meta.state    = OTA_STATE_EMPTY;
        s_meta.size     = 0U;
        s_meta.crc32    = 0U;
        s_meta.progress = 0U;
        s_meta.fail_cnt = 0U;
        s_meta.reserved = 0U;
        s_meta_idx      = 0U;
    }

    /* 上次停在"接收中"且已有数据 = 下载过程被打断（掉电/复位） */
    if ((s_meta.state == OTA_STATE_RECEIVING) && (s_meta.progress > 0U))
    {
        ota_meta_t m = s_meta;

        m.seq++;
        m.fail_cnt++;
        (void)ota_commit(&m);          /* 写失败也不影响启动，下次再记 */
    }
}

int OTA_Begin(uint32_t size, uint32_t crc32, uint16_t version)
{
    ota_meta_t m;
    uint32_t   sec_end;
    int        r;

    if (s_busy != 0U)            return OTA_ERR_STATE;
    if (size == 0U)              return OTA_ERR_PARAM;
    if (size > OTA_SLOT_B_SIZE)  return OTA_ERR_SIZE;
    if (size > OTA_FW_MAX_SIZE)  return OTA_ERR_SIZE;   /* 别踩到资源区 */

    s_size       = size;
    s_expect_crc = crc32;
    s_version    = version;
    s_pwr_fail   = 0U;
    s_stage_len  = 0U;

    /* 同一次升级被打断过？从断点继续（断点必须 4 字节对齐，否则无意义） */
    if ((s_meta.state  == OTA_STATE_RECEIVING) &&
        (s_meta.size   == size) &&
        (s_meta.crc32  == crc32) &&
        (s_meta.progress > 0U) &&
        (s_meta.progress < size) &&
        ((s_meta.progress & 3U) == 0U))
    {
        s_written   = s_meta.progress;
        s_prog_addr = OTA_SLOT_B_ADDR + s_written;

        /* 断点所在的扇区已经写过数据，绝不能再擦 */
        sec_end      = (s_written + OTA_SECTOR_SIZE - 1U) & ~(OTA_SECTOR_SIZE - 1U);
        s_erased_end = OTA_SLOT_B_ADDR + sec_end;
    }
    else
    {
        s_written    = 0U;
        s_prog_addr  = OTA_SLOT_B_ADDR;
        s_erased_end = OTA_SLOT_B_ADDR;
    }

    s_checkpoint = s_written;
    s_busy       = 0U;

    /* 立刻把"接收中 + 当前进度"落盘，这样下一次开机才知道要续传 */
    m.magic    = OTA_MAGIC;
    m.seq      = s_meta.seq + 1U;
    m.version  = version;
    m.state    = OTA_STATE_RECEIVING;
    m.size     = size;
    m.crc32    = crc32;
    m.progress = s_written;
    m.fail_cnt = s_meta.fail_cnt;
    m.reserved = 0U;

    if (ota_commit(&m) != OTA_OK)
    {
        return OTA_ERR_FLASH;
    }

    /* 在 START 阶段把本次要用的 Slot B 扇区先擦完。
     * 这样 DATA 阶段不再有 128KB 擦除造成的数秒停顿，ESP 的 ACK
     * 不会因为等待 Flash 而超时，PC 也不会在擦除期间重发 DATA
     * 导致接收环里的包被截断。 */
    r = ota_prepare(s_prog_addr, s_size - s_written);
    if (r != OTA_OK)
    {
        return r;
    }

    s_busy = 1U;
    return OTA_OK;
}

int OTA_Write(uint32_t offset, const uint8_t *data, uint16_t len)
{
    uint32_t i;
    int r;

    if (s_busy == 0U)                        return OTA_ERR_STATE;
    if (data == NULL)                        return OTA_ERR_PARAM;
    if (offset != s_written)                 return OTA_ERR_SEQ;
    if ((uint32_t)len > (s_size - s_written)) return OTA_ERR_SIZE;
    if (len == 0U)                           return OTA_OK;

    /* 掉电保护：电压已经不稳就一个字都别再写 */
    if ((s_pwr_fail != 0U) || (ota_power_low() != 0U))
    {
        s_pwr_fail = 1U;
        return OTA_ERR_POWER;
    }

    /* 先把这一段要落的所有扇区擦好；擦除函数内部会自己 Unlock/Lock */
    r = ota_prepare(s_prog_addr, len);
    if (r != OTA_OK) return r;

    HAL_FLASH_Unlock();

    for (i = 0U; i < len; i++)
    {
        s_stage[s_stage_len++] = data[i];

        if (s_stage_len == 4U)
        {
            uint32_t w = (uint32_t)s_stage[0]
                       | ((uint32_t)s_stage[1] << 8)
                       | ((uint32_t)s_stage[2] << 16)
                       | ((uint32_t)s_stage[3] << 24);

            if (ota_prog_word(s_prog_addr, w) != OTA_OK)
            {
                HAL_FLASH_Lock();
                return OTA_ERR_FLASH;
            }
            s_prog_addr += 4U;
            s_stage_len  = 0U;
            IWDG_Feed();
        }
    }

    HAL_FLASH_Lock();

    s_written += len;

    /* 每 16KB 落一次断点，掉电最多重传 16KB */
    if ((s_written - s_checkpoint) >= OTA_CHECKPOINT_SIZE)
    {
        ota_meta_t m = s_meta;

        m.seq++;
        m.state    = OTA_STATE_RECEIVING;
        m.version  = s_version;
        m.size     = s_size;
        m.crc32    = s_expect_crc;
        m.progress = s_written;
        m.fail_cnt = s_meta.fail_cnt;

        r = ota_commit(&m);
        if (r != OTA_OK) return r;

        s_checkpoint = s_written;
    }

    return OTA_OK;
}

int OTA_Finish(void)
{
    uint32_t   crc;
    ota_meta_t m;
    int r;

    if (s_busy == 0U)        return OTA_ERR_STATE;
    if (s_written != s_size) return OTA_ERR_SIZE;

    /* 最后一个不满 4 字节的字，补 0xFF 再写 */
    if (s_stage_len != 0U)
    {
        uint32_t w = 0xFFFFFFFFU;
        uint8_t  k;

        r = ota_prepare(s_prog_addr, 4U);
        if (r != OTA_OK) return r;

        for (k = 0U; k < s_stage_len; k++)
        {
            w &= ~(0xFFU << (8U * k));
            w |= ((uint32_t)s_stage[k] << (8U * k));
        }

        HAL_FLASH_Unlock();
        r = ota_prog_word(s_prog_addr, w);
        HAL_FLASH_Lock();
        if (r != OTA_OK) return r;

        s_prog_addr += 4U;
        s_stage_len  = 0U;
    }

    /* 从 Flash 回读算 CRC，防止写入内容与发来的不一致 */
    crc = ota_flash_crc(OTA_SLOT_B_ADDR, s_size);
    if (crc != s_expect_crc)
    {
        ota_meta_t bad = s_meta;

        /* Slot B already contains bad data: restart from 0 next time. */
        bad.seq++;
        bad.state    = OTA_STATE_FAILED;
        bad.size     = s_size;
        bad.crc32    = s_expect_crc;
        bad.progress = 0U;
        (void)ota_commit(&bad);

        s_busy = 0U;
        return OTA_ERR_CRC;
    }

    m.magic    = OTA_MAGIC;
    m.seq      = s_meta.seq + 1U;
    m.version  = s_version;
    m.state    = OTA_STATE_PENDING;
    m.size     = s_size;
    m.crc32    = crc;
    m.progress = s_size;
    m.fail_cnt = s_meta.fail_cnt;
    m.reserved = 0U;

    r = ota_commit(&m);
    s_busy = 0U;

    return r;
}

void OTA_Abort(void)
{
    s_busy      = 0U;
    s_stage_len = 0U;
}

void OTA_Reboot(uint32_t delay_ms)
{
    while (delay_ms > 0U)
    {
        IWDG_Feed();
        HAL_Delay(1U);
        delay_ms--;
    }
    NVIC_SystemReset();
}
