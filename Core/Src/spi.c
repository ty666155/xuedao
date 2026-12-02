/**
 ******************************************************************************
 * @file    spi.c
 * @brief   SPI1 驱动 + W25Q128 基本读写（寄存器级实现，不依赖 CubeMX）
 *
 * 硬件（依据新款 407ZGT6 原理图）：
 *   SCK  : PB3 (AF5, SPI1 remap / JTDO)
 *   MISO : PB4 (AF5, SPI1 remap / NJTRST)
 *   MOSI : PB5 (AF5, SPI1 remap)
 *   CS   : PB14 (FLASH_CS, 低有效)
 *
 * 注意：SPI1 挂在 APB2(84MHz)，这里 4 分频 = 21MHz，W25Q128 最高支持 104MHz。
 ******************************************************************************
 */
#include "spi.h"
#include "main.h"

/* 片选：新款 407ZGT6 原理图 U1 W25Q128 的 CS = PB14 */
#define W25Q_CS_PORT    GPIOB
#define W25Q_CS_PIN     GPIO_PIN_14

#define W25Q_CS_LOW()   HAL_GPIO_WritePin(W25Q_CS_PORT, W25Q_CS_PIN, GPIO_PIN_RESET)
#define W25Q_CS_HIGH()  HAL_GPIO_WritePin(W25Q_CS_PORT, W25Q_CS_PIN, GPIO_PIN_SET)

#define CMD_WRITE_ENABLE   0x06
#define CMD_READ_STATUS    0x05
#define CMD_READ_DATA      0x03
#define CMD_PAGE_PROGRAM   0x02
#define CMD_SECTOR_ERASE   0x20
#define CMD_JEDEC_ID       0x9F

/*==============================================================================
 * 1. SPI1 初始化
 *============================================================================*/
void SPI1_Init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_SPI1_CLK_ENABLE();

    /* PB14 = CS（普通输出，初始高） */
    HAL_GPIO_WritePin(W25Q_CS_PORT, W25Q_CS_PIN, GPIO_PIN_SET);
    g.Pin       = W25Q_CS_PIN;
    g.Mode      = GPIO_MODE_OUTPUT_PP;
    g.Pull      = GPIO_NOPULL;
    g.Speed     = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(W25Q_CS_PORT, &g);

    /* PB3/PB4/PB5 = SCK/MISO/MOSI，复用 AF5（SPI1 remap，JTAG 脚） */
    g.Pin       = GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5;
    g.Mode      = GPIO_MODE_AF_PP;
    g.Pull      = GPIO_NOPULL;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF5_SPI1;
    HAL_GPIO_Init(GPIOB, &g);

    /* 主机、8 位、模式 0、软件 NSS、2 分频 */
    SPI1->CR1 = 0;
    SPI1->CR2 = 0;

    SPI1->CR1 = SPI_CR1_MSTR
              | SPI_CR1_SSM
              | SPI_CR1_SSI
              | SPI_CR1_BR_0          /* 001 -> fPCLK/4 = 21MHz（稳妥值） */
              | SPI_CR1_SPE;
}

uint8_t SPI1_Transfer(uint8_t tx)
{
    uint32_t timeout = 0x100000U;

    while ((SPI1->SR & SPI_SR_TXE) == 0) {
        if (--timeout == 0) return 0xFF;
    }
    *(volatile uint8_t *)&SPI1->DR = tx;

    timeout = 0x100000U;
    while ((SPI1->SR & SPI_SR_RXNE) == 0) {
        if (--timeout == 0) return 0xFF;
    }
    return *(volatile uint8_t *)&SPI1->DR;
}

/*==============================================================================
 * 2. W25Q128 基本操作
 *============================================================================*/
static void W25Q_WriteEnable(void)
{
    W25Q_CS_LOW();
    (void)SPI1_Transfer(CMD_WRITE_ENABLE);
    W25Q_CS_HIGH();
}

static void W25Q_WaitBusy(void)
{
    uint32_t t = 0x1000000U;

    W25Q_CS_LOW();
    (void)SPI1_Transfer(CMD_READ_STATUS);
    while ((SPI1_Transfer(0xFF) & 0x01U) && --t) { }
    W25Q_CS_HIGH();
}

uint32_t W25Q_ReadID(void)
{
    uint32_t id = 0;

    W25Q_CS_LOW();
    (void)SPI1_Transfer(CMD_JEDEC_ID);
    id  = (uint32_t)SPI1_Transfer(0xFF) << 16;
    id |= (uint32_t)SPI1_Transfer(0xFF) << 8;
    id |= (uint32_t)SPI1_Transfer(0xFF);
    W25Q_CS_HIGH();

    return id;
}

uint8_t W25Q_IsPresent(void)
{
    uint32_t id = W25Q_ReadID();
    /* 0xEF4018 = W25Q128；全 0 / 全 FF 说明没接或引脚错 */
    return (id == 0x00EF4018U) ? 1 : 0;
}

int W25Q_Read(uint32_t addr, uint8_t *buf, uint32_t len)
{
    uint32_t i;

    if (addr >= W25Q_FLASH_SIZE) return W25Q_ERR;

    W25Q_CS_LOW();
    (void)SPI1_Transfer(CMD_READ_DATA);
    (void)SPI1_Transfer((uint8_t)(addr >> 16));
    (void)SPI1_Transfer((uint8_t)(addr >> 8));
    (void)SPI1_Transfer((uint8_t)(addr));
    for (i = 0; i < len; i++) buf[i] = SPI1_Transfer(0xFF);
    W25Q_CS_HIGH();

    return W25Q_OK;
}

int W25Q_PageProgram(uint32_t addr, const uint8_t *buf, uint32_t len)
{
    uint32_t i;

    if (addr >= W25Q_FLASH_SIZE || len == 0 || len > W25Q_PAGE_SIZE) return W25Q_ERR;

    W25Q_WriteEnable();

    W25Q_CS_LOW();
    (void)SPI1_Transfer(CMD_PAGE_PROGRAM);
    (void)SPI1_Transfer((uint8_t)(addr >> 16));
    (void)SPI1_Transfer((uint8_t)(addr >> 8));
    (void)SPI1_Transfer((uint8_t)(addr));
    for (i = 0; i < len; i++) (void)SPI1_Transfer(buf[i]);
    W25Q_CS_HIGH();

    W25Q_WaitBusy();
    return W25Q_OK;
}

int W25Q_SectorErase(uint32_t addr)
{
    if (addr >= W25Q_FLASH_SIZE) return W25Q_ERR;

    W25Q_WriteEnable();

    W25Q_CS_LOW();
    (void)SPI1_Transfer(CMD_SECTOR_ERASE);
    (void)SPI1_Transfer((uint8_t)(addr >> 16));
    (void)SPI1_Transfer((uint8_t)(addr >> 8));
    (void)SPI1_Transfer((uint8_t)(addr));
    W25Q_CS_HIGH();

    W25Q_WaitBusy();
    return W25Q_OK;
}
