/**
  ******************************************************************************
  * @file    boot_hw.c
  * @brief   Bootloader 硬件层（不依赖 HAL/FreeRTOS，几 KB 就能跑）
  *
  *  时钟：复位后默认 HSI 16MHz，Bootloader 不换时钟，UART 波特率按 16MHz 算。
  *  串口：USART1 PA9(TX)/PA10(RX)，115200 8N1，用于日志和救援升级。
  ******************************************************************************
  */
#include "boot_hw.h"
#include "boot.h"

static volatile uint32_t s_ms;

/*==============================================================================
 * 时钟 / 延时
 *============================================================================*/
void SystemInit(void)
{
    /* 向量表固定在 0x08000000；Bootloader 不使能 FPU，也不配 PLL */
    SCB->VTOR = 0x08000000U;
}

void SysTick_Handler(void)
{
    s_ms++;
}

uint32_t Boot_Millis(void)
{
    return s_ms;
}

void Boot_DelayMs(uint32_t ms)
{
    uint32_t t = s_ms;

    while ((uint32_t)(s_ms - t) < ms) { }
}

void Boot_HwInit(void)
{
    /* SysTick 1ms @16MHz */
    SysTick->LOAD = 16000U - 1U;
    SysTick->VAL  = 0U;
    SysTick->CTRL = (1U << 2) | (1U << 1) | (1U << 0);  /* CLKSOURCE | TICKINT | ENABLE */

    /* GPIOA / USART1 时钟 */
    RCC->AHB1ENR |= (1U << 0);      /* GPIOA */
    RCC->APB2ENR |= (1U << 4);      /* USART1 */

    /* PA9 = TX, PA10 = RX, 复用功能 AF7 */
    GPIOA->MODER   = (GPIOA->MODER & ~((3U << 18) | (3U << 20))) | (2U << 18) | (2U << 20);
    GPIOA->OTYPER &= ~((1U << 9) | (1U << 10));
    GPIOA->OSPEEDR = (GPIOA->OSPEEDR & ~((3U << 18) | (3U << 20))) | (2U << 18) | (2U << 20);
    GPIOA->PUPDR   = (GPIOA->PUPDR & ~((3U << 18) | (3U << 20))) | (1U << 20);  /* PA10 上拉 */
    GPIOA->AFR[1]  = (GPIOA->AFR[1] & ~((0xFU << 4) | (0xFU << 8))) | (7U << 4) | (7U << 8);

    /* 16MHz / (16 * 115200) = 8.68 -> BRR = 0x8B */
    USART1->BRR = 0x008BU;
    USART1->CR1 = (1U << 13) | (1U << 3) | (1U << 2);   /* UE | TE | RE */
}

/*==============================================================================
 * 串口
 *============================================================================*/
void Boot_UartPutc(char c)
{
    while ((USART1->SR & (1U << 7)) == 0U) { }          /* TXE */
    USART1->DR = (uint8_t)c;
}

void Boot_UartPuts(const char *s)
{
    while (*s) Boot_UartPutc(*s++);
}

int Boot_UartGetc(uint32_t timeout_ms)
{
    uint32_t t0 = s_ms;

    for (;;)
    {
        if ((USART1->SR & (1U << 5)) != 0U)             /* RXNE */
        {
            return (int)(USART1->DR & 0xFFU);
        }
        if ((uint32_t)(s_ms - t0) >= timeout_ms) return -1;
    }
}

int Boot_UartGetLine(char *buf, uint16_t max, uint32_t timeout_ms)
{
    uint16_t n = 0U;
    int c;

    for (;;)
    {
        c = Boot_UartGetc(timeout_ms);
        if (c < 0) return -1;
        if (c == '\n') break;
        if (c == '\r') continue;
        if (n < (uint16_t)(max - 1U)) buf[n++] = (char)c;
    }

    buf[n] = 0;
    return (int)n;
}

/*==============================================================================
 * CRC32
 *============================================================================*/
uint32_t Boot_Crc32Update(uint32_t crc, const uint8_t *p, uint32_t len)
{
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
    return crc;
}

uint32_t Boot_Crc32Flash(uint32_t addr, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t i;

    for (i = 0U; i < len; i++)
    {
        crc = Boot_Crc32Update(crc, (const uint8_t *)(addr + i), 1U);
    }
    return ~crc;
}

/*==============================================================================
 * Flash
 *============================================================================*/
static void flash_clear_errors(void)
{
    FLASH->SR = (1U << 1) | (1U << 4) | (1U << 5) | (1U << 6) | (1U << 7);
}

static int flash_wait(void)
{
    while ((FLASH->SR & (1U << 16)) != 0U) { }          /* BSY */

    if ((FLASH->SR & ((1U << 1) | (1U << 4) | (1U << 5) | (1U << 6) | (1U << 7))) != 0U)
    {
        flash_clear_errors();
        return BOOT_ERR;
    }
    return BOOT_OK;
}

void Boot_FlashUnlock(void)
{
    if ((FLASH->CR & (1U << 31)) != 0U)
    {
        FLASH->KEYR = 0x45670123U;
        FLASH->KEYR = 0xCDEF89ABU;
    }
}

void Boot_FlashLock(void)
{
    FLASH->CR |= (1U << 31);
}

int Boot_FlashEraseSector(uint32_t sector)
{
    int r;

    Boot_FlashUnlock();
    flash_clear_errors();

    FLASH->CR &= ~(3U << 8);
    FLASH->CR |= (2U << 8);                             /* PSIZE = x32 */
    FLASH->CR |= (1U << 1) | ((sector & 0x0FU) << 3);  /* SER | SNB */
    FLASH->CR |= (1U << 16);                            /* STRT */
    __DSB();

    r = flash_wait();

    FLASH->CR &= ~((1U << 1) | (1U << 16));
    Boot_FlashLock();
    return r;
}

int Boot_FlashProgramWord(uint32_t addr, uint32_t val)
{
    int r;

    Boot_FlashUnlock();
    flash_clear_errors();

    FLASH->CR &= ~(3U << 8);
    FLASH->CR |= (2U << 8);                             /* PSIZE = x32 */
    FLASH->CR |= (1U << 0);                             /* PG */

    *(volatile uint32_t *)addr = val;
    __DSB();

    r = flash_wait();

    FLASH->CR &= ~(1U << 0);
    Boot_FlashLock();
    return r;
}

/*==============================================================================
 * 跳转
 *============================================================================*/
int Boot_AppValid(uint32_t addr)
{
    uint32_t sp = *(volatile uint32_t *)addr;
    uint32_t pc = *(volatile uint32_t *)(addr + 4U);
    uint8_t  sp_ok;

    /* 这个 App 的链接脚本把 .data/栈放在 CCM RAM(0x10000000)，
     * 不是主 SRAM(0x20000000)。两种都要接受，否则 Bootloader 会
     * 把合法 App 判成 NO VALID APP，停在救援模式 -> 白屏。 */
    sp_ok = (uint8_t)((((sp >= 0x20000000U) && (sp <= 0x20020000U)) ||
                       ((sp >= 0x10000000U) && (sp <= 0x10010000U))) &&
                      ((sp & 3U) == 0U));

    if (sp_ok == 0U) return 0;
    if ((pc < BOOT_APP_ADDR) || (pc >= (BOOT_APP_ADDR + BOOT_APP_SIZE))) return 0;
    if ((pc & 1U) == 0U) return 0;

    return 1;
}

void Boot_JumpToApp(uint32_t addr)
{
    uint32_t sp = *(volatile uint32_t *)addr;
    uint32_t pc = *(volatile uint32_t *)(addr + 4U);

    if (!Boot_AppValid(addr)) return;

    __disable_irq();

    SysTick->CTRL = 0U;
    SysTick->LOAD = 0U;
    SysTick->VAL  = 0U;
    USART1->CR1   = 0U;

    SCB->VTOR = addr;
    __DSB();
    __ISB();

    __set_MSP(sp);
    __enable_irq();

    ((void (*)(void))pc)();
}
