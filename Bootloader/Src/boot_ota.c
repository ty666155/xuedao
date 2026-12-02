/**
  ******************************************************************************
  * @file    boot_ota.c
  * @brief   Bootloader OTA 逻辑
  *
  *  启动时：
  *    1. 读两份元数据，取 seq 大的有效副本
  *    2. 如果 state=PENDING：先校验 Slot B 的 CRC，再擦 Slot A、搬运、再校验
  *    3. 只有全部成功才写 INSTALLED；中途失败保持 PENDING，下次开机重试
  *
  *  串口救援（USART1 115200）：
  *    PC 发一行  START <size> <crc32> <ver>\n
  *    收到 OK 后按 1024 字节一块发原始 bin，每块等一个 'K'
  *    发完校验 CRC、写 PENDING、复位，重启后自动安装
  ******************************************************************************
  */
#include "boot_ota.h"
#include "boot_hw.h"
#include "boot.h"

#include <stdio.h>
#include <string.h>

static ota_meta_t s_meta;
static uint8_t    s_meta_idx;
static uint8_t    s_meta_ok;

/*==============================================================================
 * 元数据
 *============================================================================*/
static uint8_t meta_valid(const ota_meta_t *m)
{
    if (m->magic != OTA_MAGIC) return 0U;
    if (m->state > OTA_STATE_FAILED) return 0U;
    if (m->size > BOOT_SLOT_B_SIZE) return 0U;
    return 1U;
}

static int write_meta(const ota_meta_t *m)
{
    uint8_t  idx = (uint8_t)((s_meta_idx == 0U) ? 1U : 0U);
    uint32_t addr = (idx == 0U) ? BOOT_META0_ADDR : BOOT_META1_ADDR;
    uint32_t sec  = (idx == 0U) ? BOOT_META0_SECTOR : BOOT_META1_SECTOR;
    const uint32_t *w = (const uint32_t *)m;
    uint32_t i;

    if (Boot_FlashEraseSector(sec) != BOOT_OK) return BOOT_ERR;

    for (i = 0U; i < (sizeof(ota_meta_t) / 4U); i++)
    {
        if (Boot_FlashProgramWord(addr + i * 4U, w[i]) != BOOT_OK)
        {
            return BOOT_ERR;
        }
    }

    s_meta     = *m;
    s_meta_idx = idx;
    s_meta_ok  = 1U;
    return BOOT_OK;
}

void Boot_OtaInit(void)
{
    const ota_meta_t *m0 = (const ota_meta_t *)BOOT_META0_ADDR;
    const ota_meta_t *m1 = (const ota_meta_t *)BOOT_META1_ADDR;
    uint8_t v0 = meta_valid(m0);
    uint8_t v1 = meta_valid(m1);

    s_meta_ok  = 0U;
    s_meta_idx = 0U;

    if ((v0 != 0U) && (v1 != 0U))
    {
        if (m1->seq >= m0->seq) { s_meta = *m1; s_meta_idx = 1U; }
        else                    { s_meta = *m0; s_meta_idx = 0U; }
        s_meta_ok = 1U;
    }
    else if (v1 != 0U) { s_meta = *m1; s_meta_idx = 1U; s_meta_ok = 1U; }
    else if (v0 != 0U) { s_meta = *m0; s_meta_idx = 0U; s_meta_ok = 1U; }
    else
    {
        memset(&s_meta, 0, sizeof(s_meta));
        s_meta.magic = OTA_MAGIC;
        s_meta.state = OTA_STATE_EMPTY;
    }
}

const ota_meta_t *Boot_OtaMeta(void)
{
    return &s_meta;
}

/*==============================================================================
 * 安装（Slot B -> Slot A）
 *============================================================================*/
int Boot_OtaInstall(void)
{
    ota_meta_t m;
    uint32_t   crc;
    uint32_t   i;
    uint32_t   sec;

    if ((s_meta_ok == 0U) || (s_meta.state != OTA_STATE_PENDING)) return 0;

    if ((s_meta.size == 0U) || (s_meta.size > BOOT_APP_SIZE))
    {
        m = s_meta;
        m.seq++;
        m.state = OTA_STATE_FAILED;
        (void)write_meta(&m);
        return 0;
    }

    /* 先校验下载区，绝不先擦掉还能跑的老 App */
    crc = Boot_Crc32Flash(BOOT_SLOT_B_ADDR, s_meta.size);
    if (crc != s_meta.crc32)
    {
        m = s_meta;
        m.seq++;
        m.state = OTA_STATE_FAILED;
        (void)write_meta(&m);
        return 0;
    }

    for (sec = BOOT_APP_FIRST_SECTOR; sec <= BOOT_APP_LAST_SECTOR; sec++)
    {
        if (Boot_FlashEraseSector(sec) != BOOT_OK) return 0;   /* 保持 PENDING */
    }

    for (i = 0U; i < s_meta.size; i += 4U)
    {
        uint32_t w = *(volatile uint32_t *)(BOOT_SLOT_B_ADDR + i);

        if (Boot_FlashProgramWord(BOOT_APP_ADDR + i, w) != BOOT_OK)
        {
            return 0;                                          /* 保持 PENDING */
        }
    }

    if (Boot_Crc32Flash(BOOT_APP_ADDR, s_meta.size) != s_meta.crc32)
    {
        return 0;                                              /* 保持 PENDING */
    }

    m = s_meta;
    m.seq++;
    m.state = OTA_STATE_INSTALLED;
    (void)write_meta(&m);
    return 1;
}

/*==============================================================================
 * 串口救援
 *============================================================================*/
static void print_status(void)
{
    char buf[96];

    (void)snprintf(buf, sizeof(buf), "STATUS state=%u ver=%u size=%lu crc=%08lX\r\n",
                   (unsigned)s_meta.state,
                   (unsigned)s_meta.version,
                   (unsigned long)s_meta.size,
                   (unsigned long)s_meta.crc32);
    Boot_UartPuts(buf);
}

int Boot_OtaRescue(void)
{
    char     line[96];
    unsigned long size, crc_in;
    unsigned int  ver;
    uint32_t crc;
    uint32_t got;
    uint32_t wr;
    uint32_t sec;
    uint8_t  stage[4];
    uint8_t  slen;
    int      n;
    ota_meta_t m;

    Boot_UartPuts("RESCUE> START <size> <crc32> <ver>  (QUERY for status)\r\n");

    n = Boot_UartGetLine(line, sizeof(line), 60000U);
    if (n <= 0) return 0;

    if (strncmp(line, "QUERY", 5U) == 0)
    {
        print_status();
        return 0;
    }

    if (sscanf(line, "START %lu %lu %u", &size, &crc_in, &ver) != 3)
    {
        Boot_UartPuts("ERR CMD\r\n");
        return 0;
    }

    if ((size == 0U) || (size > BOOT_APP_SIZE))
    {
        Boot_UartPuts("ERR SIZE\r\n");
        return 0;
    }

    Boot_UartPuts("ERASE...\r\n");
    for (sec = BOOT_B_FIRST_SECTOR; sec <= BOOT_B_LAST_SECTOR; sec++)
    {
        if (Boot_FlashEraseSector(sec) != BOOT_OK)
        {
            Boot_UartPuts("ERR ERASE\r\n");
            return 0;
        }
    }

    Boot_UartPuts("OK\r\n");

    crc  = 0xFFFFFFFFU;
    got  = 0U;
    wr   = BOOT_SLOT_B_ADDR;
    slen = 0U;

    while (got < (uint32_t)size)
    {
        uint32_t block = (uint32_t)size - got;
        uint32_t i;

        if (block > 1024U) block = 1024U;

        Boot_FlashUnlock();

        for (i = 0U; i < block; i++)
        {
            int c = Boot_UartGetc(5000U);
            uint8_t v;

            if (c < 0)
            {
                Boot_FlashLock();
                Boot_UartPuts("ERR TIMEOUT\r\n");
                return 0;
            }

            v = (uint8_t)c;
            crc = Boot_Crc32Update(crc, &v, 1U);
            stage[slen++] = v;

            if (slen == 4U)
            {
                uint32_t word = (uint32_t)stage[0]
                              | ((uint32_t)stage[1] << 8)
                              | ((uint32_t)stage[2] << 16)
                              | ((uint32_t)stage[3] << 24);

                if (Boot_FlashProgramWord(wr, word) != BOOT_OK)
                {
                    Boot_FlashLock();
                    Boot_UartPuts("ERR FLASH\r\n");
                    return 0;
                }
                wr += 4U;
                slen = 0U;
            }
        }

        Boot_FlashLock();
        got += block;
        Boot_UartPutc('K');
    }

    /* 最后不满 4 字节，补 0xFF 写入 */
    if (slen != 0U)
    {
        uint32_t word = 0xFFFFFFFFU;
        uint8_t k;

        for (k = 0U; k < slen; k++)
        {
            word &= ~(0xFFU << (8U * k));
            word |= ((uint32_t)stage[k] << (8U * k));
        }

        if (Boot_FlashProgramWord(wr, word) != BOOT_OK)
        {
            Boot_UartPuts("ERR FLASH\r\n");
            return 0;
        }
    }

    if (~crc != (uint32_t)crc_in)
    {
        Boot_UartPuts("ERR CRC\r\n");
        return 0;
    }

    m.magic    = OTA_MAGIC;
    m.seq      = s_meta.seq + 1U;
    m.version  = (uint16_t)ver;
    m.state    = OTA_STATE_PENDING;
    m.size     = (uint32_t)size;
    m.crc32    = (uint32_t)crc_in;
    m.progress = (uint32_t)size;
    m.fail_cnt = s_meta.fail_cnt;
    m.reserved = 0U;

    if (write_meta(&m) != BOOT_OK)
    {
        Boot_UartPuts("ERR META\r\n");
        return 0;
    }

    Boot_UartPuts("DONE\r\n");
    Boot_DelayMs(200U);
    NVIC_SystemReset();

    return 0;
}
