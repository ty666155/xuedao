/**
  ******************************************************************************
  * @file    main.c
  * @brief   F407 OTA Bootloader
  *
  *  上电流程：
  *    UART 日志 -> 读元数据 -> 有 PENDING 就搬 B->A -> 校验 App
  *    -> 1.5 秒内收到 'R' 进串口救援
  *    -> 否则跳到 0x08010000
  ******************************************************************************
  */
#include "boot.h"
#include "boot_hw.h"
#include "boot_ota.h"

#include <stdio.h>

static void banner(void)
{
    const ota_meta_t *m = Boot_OtaMeta();

    Boot_UartPuts("\r\n================================\r\n");
    Boot_UartPuts(" OTA Bootloader  F407  v1.0\r\n");
    Boot_UartPuts(" App @ 0x08010000  SlotB @ 0x08080000\r\n");
    Boot_UartPuts("================================\r\n");

    {
        char buf[80];
        (void)snprintf(buf, sizeof(buf), "META state=%u ver=%u size=%lu seq=%lu\r\n",
                       (unsigned)m->state,
                       (unsigned)m->version,
                       (unsigned long)m->size,
                       (unsigned long)m->seq);
        Boot_UartPuts(buf);
    }
}

int main(void)
{
    Boot_HwInit();

    Boot_UartPuts("\r\nBOOT\r\n");

    Boot_OtaInit();
    banner();

    if (Boot_OtaInstall() != 0)
    {
        Boot_UartPuts("INSTALL OK\r\n");
    }

    if (Boot_AppValid(BOOT_APP_ADDR))
    {
        int c;

        Boot_UartPuts("APP VALID, [R] rescue within 1.5s...\r\n");

        c = Boot_UartGetc(1500U);
        if ((c == 'R') || (c == 'r'))
        {
            for (;;)
            {
                (void)Boot_OtaRescue();
            }
        }

        Boot_JumpToApp(BOOT_APP_ADDR);
    }

    Boot_UartPuts("NO VALID APP, rescue mode\r\n");

    for (;;)
    {
        (void)Boot_OtaRescue();
    }
}
