/**
  ******************************************************************************
  * @file    bsp_lcd.c
  * @brief   ILI9341 TFT LCD 驱动（FSMC 16 位并口，NE4 + A6）
  *
  * 移植自 D:\led原码\20260707_PORTRAIT_LCD_TOUCH_TEST\BSP\bsp_lcd.c
  * （同一块板子实测点亮的版本），关键点完全保留：
  *
  *   1. RS = A6，用 0x6C00007E 作命令地址、0x6C000080 作数据地址。
  *      0x7E 的 bit7(A6)=0，+2 后 0x80 的 bit7(A6)=1，正好用一次自增完成
  *      "命令/数据"切换；这是参考工程的做法，不能改成 0x080 偏移的写法。
  *
  *   2. FSMC 写时序最后被改成 ADDSET=3、DATAST=2（参考工程实测值）。
  *      HAL 默认给的 9/8 反而点不亮，说明这块屏对写脉冲宽度挑得很；
  *      本工程 HCLK 只有 84MHz（参考工程 168MHz），同样的寄存器值实际
  *      脉冲宽度是参考工程的两倍，更加稳妥。
  *
  *   3. 横屏 MADCTL = 0x68（MX|MV|BGR），不是常见的 0x28；
  *      0x28 少一个 MX 位，图像会左右镜像。
  *
  *   4. 复位走 PC0 硬件复位 + 0x01 软复位，两条都保留。
  ******************************************************************************
  */
#include "bsp_lcd.h"
#include <stddef.h>
#include "main.h"
#include "usart.h"
#include "iwdg.h"

/*==============================================================================
 * 1. 地址与配置
 *============================================================================*/
#define LCD_BASE_ADDR       ((uint32_t)0x6C000000U)

/* A6 接法：命令地址 bit7=0，数据地址 bit7=1（+2 自然进位） */
#define RS_A6_REG_OFFSET    0x0000007EU
#define RS_A6_RAM_OFFSET    0x00000080U
/* A10 接法：bit11 同理 */
#define RS_A10_REG_OFFSET   0x000007FEU
#define RS_A10_RAM_OFFSET   0x00000800U

/* 主复位：新款 407ZGT6 J6 pin17 = PC0
 * 备用复位：部分旧 3.2 寸模块/旧板用 PB15；上电探测 ID 失败时自动切换。
 * 这两个脚在 J6 上不会同时接屏，所以都配成输出、默认高不会互相影响。 */
#define LCD_RST_PORT        GPIOC
#define LCD_RST_PIN         GPIO_PIN_0
#define LCD_RST_ALT_PORT    GPIOB
#define LCD_RST_ALT_PIN     GPIO_PIN_15

static GPIO_TypeDef *s_rst_port = LCD_RST_PORT;
static uint16_t      s_rst_pin  = LCD_RST_PIN;

#define LCD_RST_0()         HAL_GPIO_WritePin(s_rst_port, s_rst_pin, GPIO_PIN_RESET)
#define LCD_RST_1()         HAL_GPIO_WritePin(s_rst_port, s_rst_pin, GPIO_PIN_SET)

static void lcd_rst_use(GPIO_TypeDef *port, uint16_t pin)
{
    s_rst_port = port;
    s_rst_pin  = pin;
    HAL_GPIO_WritePin(port, pin, GPIO_PIN_SET);
}

/* 扫描方向（0x36）：bit7 MY, bit6 MX, bit5 MV, bit3 BGR
 * 参考工程实测：竖屏 0x08，横屏 0x68 */
#define LCD_MADCTL_DIR0     0x08U   /* 竖屏 240x320 */
#define LCD_MADCTL_DIR1     0x68U   /* 横屏 320x240（仪表盘） */
#define LCD_MADCTL_DIR2     0xC8U   /* 竖屏 180 度 */
#define LCD_MADCTL_DIR3     0xA8U   /* 横屏 180 度 */

/*==============================================================================
 * 2. 状态
 *============================================================================*/
typedef struct
{
    uint16_t width;
    uint16_t height;
    uint16_t id;
    uint16_t wramcmd;
    uint16_t setxcmd;
    uint16_t setycmd;
    uint8_t  dir;
} LCD_DataStruct;

static LCD_DataStruct lcd_data;

static volatile uint16_t *s_reg = (volatile uint16_t *)(LCD_BASE_ADDR | RS_A6_REG_OFFSET);
static volatile uint16_t *s_ram = (volatile uint16_t *)(LCD_BASE_ADDR | RS_A6_RAM_OFFSET);
static uint32_t s_rs_offset = RS_A6_REG_OFFSET;
static uint32_t s_id = 0xFFFFFFFFU;

static void lcd_dbg_str(const char *s);   /* defined later */

/*==============================================================================
 * 3. 底层读写（与参考工程等价）
 *============================================================================*/
static void LCD_WR_REG(uint16_t reg)
{
    *s_reg = reg;
}

static void LCD_WR_DATA(uint16_t dat)
{
    *s_ram = dat;
}

static uint16_t LCD_RD_DATA(void)
{
    return *s_ram;
}

static void lcd_delay_feed(uint32_t ms)
{
    while (ms > 0U)
    {
        uint32_t d = (ms > 50U) ? 50U : ms;
        HAL_Delay(d);
        IWDG_Feed();          /* 初始化可能超过看门狗周期，顺手喂狗 */
        ms -= d;
    }
}

static void lcd_set_rs(uint32_t reg_off, uint32_t ram_off)
{
    s_rs_offset = reg_off;
    s_reg = (volatile uint16_t *)(LCD_BASE_ADDR | reg_off);
    s_ram = (volatile uint16_t *)(LCD_BASE_ADDR | ram_off);
}

/*==============================================================================
 * 4. GPIO / FSMC
 *============================================================================*/
static void lcd_gpio_init(void)
{
    GPIO_InitTypeDef g;

    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    /* PC0 = 主复位（J6 pin17），PB15 = 旧模块备用复位；都推挽输出、默认高 */
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_MEDIUM;

    g.Pin = LCD_RST_PIN;
    HAL_GPIO_Init(LCD_RST_PORT, &g);
    LCD_RST_1();

    g.Pin = LCD_RST_ALT_PIN;
    HAL_GPIO_Init(LCD_RST_ALT_PORT, &g);
    HAL_GPIO_WritePin(LCD_RST_ALT_PORT, LCD_RST_ALT_PIN, GPIO_PIN_SET);

    g.Mode      = GPIO_MODE_AF_PP;
    g.Pull      = GPIO_PULLUP;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF12_FSMC;

    /* PD0 PD1 PD4 PD5 PD8 PD9 PD10 PD14 PD15 */
    g.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5 |
            GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOD, &g);

    /* PE7..PE15 = D4..D12 */
    g.Pin = GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 |
            GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOE, &g);

    /* PF12 = FSMC_A6（RS，主用） */
    g.Pin = GPIO_PIN_12;
    HAL_GPIO_Init(GPIOF, &g);

    /* PG12 = FSMC_NE4（CS） */
    g.Pin = GPIO_PIN_12;
    HAL_GPIO_Init(GPIOG, &g);

#if (BSP_LCD_RS_MODE == 1) || (BSP_LCD_RS_MODE == 2)
    /* PG0 = FSMC_A10（部分彩屏模块的 RS 接法），自动识别时才配置 */
    g.Pin = GPIO_PIN_0;
    HAL_GPIO_Init(GPIOG, &g);
#endif
}

/*
 * 等价于参考工程的 HAL_SRAM_Init(...) + 写时序补丁：
 *   BCR4  = MBKEN | 16 位 | WREN | EXTMOD
 *   BTR4  = 读 ADDSET=15, DATAST=60
 *   BWTR4 = 写 ADDSET=3,  DATAST=2
 * 这里直接写寄存器，省掉 HAL_SRAM 模块（本工程没开 HAL_SRAM_MODULE_ENABLED）。
 */
static void lcd_fsmc_init(void)
{
    __HAL_RCC_FSMC_CLK_ENABLE();

    FSMC_Bank1->BTCR[6]  = 0U;
    FSMC_Bank1->BTCR[7]  = 0U;
    FSMC_Bank1E->BWTR[6] = 0U;

    FSMC_Bank1->BTCR[6] = FSMC_BCR1_MBKEN | FSMC_BCR1_MWID_0 |
                          FSMC_BCR1_WREN  | FSMC_BCR1_EXTMOD;

    FSMC_Bank1->BTCR[7]  = (15U << 0) | (60U << 8);   /* 读时序 */
    FSMC_Bank1E->BWTR[6] = (3U  << 0) | (2U  << 8);   /* 写时序（实测值） */
}

static void lcd_hw_reset(void)
{
    LCD_RST_0();
    lcd_delay_feed(50U);
    LCD_RST_1();
    lcd_delay_feed(50U);
}

/*==============================================================================
 * 5. 显示控制
 *============================================================================*/
void BSP_LCD_DisplayDir(uint8_t dir)
{
    lcd_data.dir = dir;

    if (dir == 0U)
    {
        lcd_data.width  = 240U;
        lcd_data.height = 320U;
        LCD_WR_REG(0x36); LCD_WR_DATA(LCD_MADCTL_DIR0);
    }
    else if (dir == 1U)
    {
        lcd_data.width  = 320U;
        lcd_data.height = 240U;
        LCD_WR_REG(0x36); LCD_WR_DATA(LCD_MADCTL_DIR1);
    }
    else if (dir == 2U)
    {
        lcd_data.width  = 240U;
        lcd_data.height = 320U;
        LCD_WR_REG(0x36); LCD_WR_DATA(LCD_MADCTL_DIR2);
    }
    else
    {
        lcd_data.width  = 320U;
        lcd_data.height = 240U;
        LCD_WR_REG(0x36); LCD_WR_DATA(LCD_MADCTL_DIR3);
    }

    lcd_data.wramcmd = 0x2CU;
    lcd_data.setxcmd = 0x2AU;
    lcd_data.setycmd = 0x2BU;
}

void BSP_LCD_SetCursor(uint16_t x, uint16_t y)
{
    LCD_WR_REG(lcd_data.setxcmd);
    LCD_WR_DATA((uint16_t)(x >> 8));
    LCD_WR_DATA((uint16_t)(x & 0xFFU));
    LCD_WR_REG(lcd_data.setycmd);
    LCD_WR_DATA((uint16_t)(y >> 8));
    LCD_WR_DATA((uint16_t)(y & 0xFFU));
}

void BSP_LCD_SetWindow(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    LCD_WR_REG(lcd_data.setxcmd);          /* 0x2A CASET */
    LCD_WR_DATA((uint16_t)(x1 >> 8));
    LCD_WR_DATA((uint16_t)(x1 & 0xFFU));
    LCD_WR_DATA((uint16_t)(x2 >> 8));
    LCD_WR_DATA((uint16_t)(x2 & 0xFFU));

    LCD_WR_REG(lcd_data.setycmd);          /* 0x2B RASET */
    LCD_WR_DATA((uint16_t)(y1 >> 8));
    LCD_WR_DATA((uint16_t)(y1 & 0xFFU));
    LCD_WR_DATA((uint16_t)(y2 >> 8));
    LCD_WR_DATA((uint16_t)(y2 & 0xFFU));
}

static void BSP_LCD_WriteRAM_Prepare(void)
{
    LCD_WR_REG(lcd_data.wramcmd);          /* 0x2C */
}

void BSP_LCD_ColorFill(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2,
                       const uint16_t *color)
{
    uint32_t n;
    const uint16_t *p = color;

    if (p == NULL) return;
    if (x1 > x2 || y1 > y2) return;
    if (x2 >= lcd_data.width || y2 >= lcd_data.height) return;

    BSP_LCD_SetWindow(x1, y1, x2, y2);
    BSP_LCD_WriteRAM_Prepare();

    n = (uint32_t)(x2 - x1 + 1U) * (uint32_t)(y2 - y1 + 1U);
    while (n--)
    {
        *s_ram = *p++;                     /* 连续写 GRAM，地址自增 */
    }
}

void BSP_LCD_FillRect(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2,
                      const uint16_t *color)
{
    BSP_LCD_ColorFill(x1, y1, x2, y2, color);
}

void BSP_LCD_Clear(uint16_t color)
{
    uint32_t n = (uint32_t)lcd_data.width * (uint32_t)lcd_data.height;

    BSP_LCD_SetWindow(0U, 0U, (uint16_t)(lcd_data.width - 1U),
                                (uint16_t)(lcd_data.height - 1U));
    BSP_LCD_WriteRAM_Prepare();

    while (n--)
    {
        *s_ram = color;
    }
}

void BSP_LCD_Fill(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t color)
{
    uint32_t n;

    if (x1 > x2 || y1 > y2) return;
    if (x2 >= lcd_data.width || y2 >= lcd_data.height) return;

    BSP_LCD_SetWindow(x1, y1, x2, y2);
    BSP_LCD_WriteRAM_Prepare();

    n = (uint32_t)(x2 - x1 + 1U) * (uint32_t)(y2 - y1 + 1U);
    while (n--)
    {
        *s_ram = color;
    }
}

void BSP_LCD_DrawPoint(uint16_t x, uint16_t y, uint16_t color)
{
    if (x >= lcd_data.width || y >= lcd_data.height) return;

    BSP_LCD_SetWindow(x, y, x, y);
    BSP_LCD_WriteRAM_Prepare();
    *s_ram = color;
}

void BSP_LCD_DisplayOn(void)  { LCD_WR_REG(0x29); }
void BSP_LCD_DisplayOff(void) { LCD_WR_REG(0x28); }

/*==============================================================================
 * 6. 识别
 *============================================================================*/
static uint32_t lcd_read_id9341(void)
{
    uint32_t id;

    LCD_WR_REG(0xD3);
    (void)LCD_RD_DATA();                       /* dummy */
    id  = ((uint32_t)(LCD_RD_DATA() & 0xFFU)) << 16;
    id |= ((uint32_t)(LCD_RD_DATA() & 0xFFU)) << 8;
    id |=  (uint32_t)(LCD_RD_DATA() & 0xFFU);
    return id;
}

#if (BSP_LCD_RS_MODE == 2)
/* 返回 0 = 成功识别 9341，1 = 失败 */
static uint8_t lcd_try_rs(uint32_t reg_off, uint32_t ram_off, uint32_t *id)
{
    lcd_set_rs(reg_off, ram_off);
    lcd_hw_reset();

    *id = lcd_read_id9341();
    return ((*id & 0xFFFFU) == 0x9341U) ? 0U : 1U;
}
#endif

static void lcd_probe(void)
{
#if (BSP_LCD_RS_MODE == 0)
    lcd_set_rs(RS_A6_REG_OFFSET, RS_A6_RAM_OFFSET);

    lcd_rst_use(LCD_RST_PORT, LCD_RST_PIN);
    lcd_hw_reset();
    s_id = lcd_read_id9341();

    if ((s_id & 0xFFFFU) != 0x9341U)
    {
        /* 兼容旧屏模块：复位在 PB15，不在 J6 pin17 */
        lcd_rst_use(LCD_RST_ALT_PORT, LCD_RST_ALT_PIN);
        lcd_hw_reset();
        s_id = lcd_read_id9341();

        if ((s_id & 0xFFFFU) == 0x9341U)
        {
            lcd_dbg_str("LCD: reset fallback = PB15\r\n");
        }
        else
        {
            lcd_rst_use(LCD_RST_PORT, LCD_RST_PIN);
            lcd_hw_reset();
            s_id = 0xFFFFFFFFU;
        }
    }
#elif (BSP_LCD_RS_MODE == 1)
    lcd_set_rs(RS_A10_REG_OFFSET, RS_A10_RAM_OFFSET);
    lcd_hw_reset();
    s_id = lcd_read_id9341();
#else
    uint32_t id = 0U;

    /* 先用 A6（参考工程实测接法），不行再试 A10 */
    if (lcd_try_rs(RS_A6_REG_OFFSET, RS_A6_RAM_OFFSET, &id) == 0U)
    {
        s_id = id;
    }
    else if (lcd_try_rs(RS_A10_REG_OFFSET, RS_A10_RAM_OFFSET, &id) == 0U)
    {
        s_id = id;
    }
    else
    {
        lcd_set_rs(RS_A6_REG_OFFSET, RS_A6_RAM_OFFSET);
        s_id = 0xFFFFFFFFU;
    }
#endif
}

/*==============================================================================
 * 7. ILI9341 初始化序列（与参考工程逐条一致）
 *============================================================================*/
static void ili9341_reg_init(void)
{
    LCD_WR_REG(0xCF);
    LCD_WR_DATA(0x00); LCD_WR_DATA(0xC1); LCD_WR_DATA(0x30);

    LCD_WR_REG(0xED);
    LCD_WR_DATA(0x64); LCD_WR_DATA(0x03); LCD_WR_DATA(0x12); LCD_WR_DATA(0x81);

    LCD_WR_REG(0xE8);
    LCD_WR_DATA(0x85); LCD_WR_DATA(0x10); LCD_WR_DATA(0x7A);

    LCD_WR_REG(0xCB);
    LCD_WR_DATA(0x39); LCD_WR_DATA(0x2C); LCD_WR_DATA(0x00);
    LCD_WR_DATA(0x34); LCD_WR_DATA(0x02);

    LCD_WR_REG(0xF7); LCD_WR_DATA(0x20);

    LCD_WR_REG(0xEA); LCD_WR_DATA(0x00); LCD_WR_DATA(0x00);

    LCD_WR_REG(0xC0); LCD_WR_DATA(0x1B);       /* Power control */
    LCD_WR_REG(0xC1); LCD_WR_DATA(0x01);       /* Power control */
    LCD_WR_REG(0xC5); LCD_WR_DATA(0x30); LCD_WR_DATA(0x30);
    LCD_WR_REG(0xC7); LCD_WR_DATA(0xB7);

    LCD_WR_REG(0x36); LCD_WR_DATA(0x48);       /* 下面 DisplayDir 会覆盖 */

    LCD_WR_REG(0x3A); LCD_WR_DATA(0x55);       /* RGB565 */

    LCD_WR_REG(0xB1); LCD_WR_DATA(0x00); LCD_WR_DATA(0x1A);
    LCD_WR_REG(0xB6); LCD_WR_DATA(0x0A); LCD_WR_DATA(0xA2);

    LCD_WR_REG(0xF2); LCD_WR_DATA(0x00);
    LCD_WR_REG(0x26); LCD_WR_DATA(0x01);

    LCD_WR_REG(0xE0);                          /* 正伽马 */
    LCD_WR_DATA(0x0F); LCD_WR_DATA(0x2A); LCD_WR_DATA(0x28); LCD_WR_DATA(0x08);
    LCD_WR_DATA(0x0E); LCD_WR_DATA(0x08); LCD_WR_DATA(0x54); LCD_WR_DATA(0xA9);
    LCD_WR_DATA(0x43); LCD_WR_DATA(0x0A); LCD_WR_DATA(0x0F); LCD_WR_DATA(0x00);
    LCD_WR_DATA(0x00); LCD_WR_DATA(0x00); LCD_WR_DATA(0x00);

    LCD_WR_REG(0xE1);                          /* 负伽马 */
    LCD_WR_DATA(0x00); LCD_WR_DATA(0x15); LCD_WR_DATA(0x17); LCD_WR_DATA(0x07);
    LCD_WR_DATA(0x11); LCD_WR_DATA(0x06); LCD_WR_DATA(0x2B); LCD_WR_DATA(0x56);
    LCD_WR_DATA(0x3C); LCD_WR_DATA(0x05); LCD_WR_DATA(0x10); LCD_WR_DATA(0x0F);
    LCD_WR_DATA(0x3F); LCD_WR_DATA(0x3F); LCD_WR_DATA(0x0F);

    /* 竖屏全窗口，随后 DisplayDir 会按方向重设 */
    LCD_WR_REG(0x2B);
    LCD_WR_DATA(0x00); LCD_WR_DATA(0x00); LCD_WR_DATA(0x01); LCD_WR_DATA(0x3F);
    LCD_WR_REG(0x2A);
    LCD_WR_DATA(0x00); LCD_WR_DATA(0x00); LCD_WR_DATA(0x00); LCD_WR_DATA(0xEF);

    LCD_WR_REG(0x11);                          /* Sleep out */
    lcd_delay_feed(120U);
    LCD_WR_REG(0x29);                          /* Display on */
    lcd_delay_feed(20U);
}

/*==============================================================================
 * 8. 调试输出
 *============================================================================*/
#if BSP_LCD_DEBUG_UART
static void lcd_dbg_str(const char *s)
{
    uint16_t n = 0U;
    while (s[n] != '\0' && n < 100U) n++;
    (void)HAL_UART_Transmit(&huart1, (uint8_t *)s, n, 100U);
}

static void lcd_dbg_hex(const char *tag, uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    char buf[48];
    uint32_t i = 0U;
    int sh;

    while (*tag != '\0' && i < 26U) buf[i++] = *tag++;
    buf[i++] = '0'; buf[i++] = 'x';
    for (sh = 28; sh >= 0; sh -= 4) buf[i++] = hex[(v >> sh) & 0x0FU];
    buf[i++] = '\r'; buf[i++] = '\n';

    (void)HAL_UART_Transmit(&huart1, (uint8_t *)buf, (uint16_t)i, 100U);
}
#else
static void lcd_dbg_str(const char *s) { (void)s; }
static void lcd_dbg_hex(const char *tag, uint32_t v) { (void)tag; (void)v; }
#endif

/*==============================================================================
 * 9. 总初始化
 *============================================================================*/
void BSP_LCD_Init(void)
{
    lcd_dbg_str("LCD: GPIO init\r\n");
    lcd_gpio_init();

    lcd_dbg_str("LCD: FSMC init\r\n");
    lcd_fsmc_init();

    lcd_dbg_str("LCD: probe RS/ID\r\n");
    lcd_probe();
    lcd_dbg_hex("LCD ID = ", s_id);
    lcd_dbg_hex("LCD RS = ", s_rs_offset);

    if ((s_id & 0xFFFFU) != 0x9341U)
    {
        lcd_dbg_str("LCD: ID NOT 0x9341, force ILI9341\r\n");
    }

    lcd_hw_reset();                 /* 再复位一次，确保进初始化前状态干净 */
    LCD_WR_REG(0x01);               /* 软件复位 */
    lcd_delay_feed(120U);

    lcd_dbg_str("LCD: ILI9341 reg init\r\n");
    ili9341_reg_init();

    BSP_LCD_DisplayDir((uint8_t)BSP_LCD_ROTATION);
    BSP_LCD_Clear(0x0000U);
    BSP_LCD_Backlight(1U);

    lcd_data.id = 0x9341U;                                /* 本驱动只支持 ILI9341 */

#if BSP_LCD_BOOT_TEST
    lcd_dbg_str("LCD: color test R/G/B/W\r\n");
    BSP_LCD_Clear(0xF800U); lcd_delay_feed(150U);   /* 红 */
    BSP_LCD_Clear(0x07E0U); lcd_delay_feed(150U);   /* 绿 */
    BSP_LCD_Clear(0x001FU); lcd_delay_feed(150U);   /* 蓝 */
    BSP_LCD_Clear(0xFFFFU); lcd_delay_feed(150U);   /* 白 */
    BSP_LCD_Clear(0x0000U);
#endif

    lcd_dbg_str("LCD: init done\r\n");
}

uint32_t BSP_LCD_ReadID(void)
{
    return s_id;
}

uint32_t BSP_LCD_GetRsOffset(void)
{
    return s_rs_offset;
}

#if defined(__CC_ARM)
__weak void BSP_LCD_Backlight(uint8_t on)
#else
__attribute__((weak)) void BSP_LCD_Backlight(uint8_t on)
#endif
{
    (void)on;    /* 本板背光硬件常亮，无 GPIO 控制 */
}
