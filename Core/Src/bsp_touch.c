/**
 ******************************************************************************
 * @file    bsp_touch.c
 * @brief   XPT2046 电阻触摸驱动（GPIO 模拟 SPI）
 *
 * 协议（与正点原子 touch.c 一致）：
 *   命令 0xD0 读 X、0x90 读 Y；8 位命令 + 6us 转换 + 16 位读回，取高 12 位。
 *   每次坐标读 5 遍，排序后去掉最大最小取平均；再连续读两遍比对，
 *   相差超过 50 认为抖动，丢弃。
 *
 * 为什么用软件 SPI：
 *   触摸和 W25Q128 都在 SPI 上容易抢总线，XPT2046 时钟只要 <2MHz，
 *   软件模拟最省事，也不占硬件 SPI。
 *
 * 坐标方向不对时，只改下面 4 个宏（SWAP / INVERT）即可。
 ******************************************************************************
 */
#include "bsp_touch.h"
#include "bsp_lcd.h"
#include "main.h"

/*==============================================================================
 * 1. 引脚与参数
 *============================================================================*/
#define T_CS_PORT       GPIOC
#define T_CS_PIN        GPIO_PIN_13
#define T_SCK_PORT      GPIOB
#define T_SCK_PIN       GPIO_PIN_0
#define T_MISO_PORT     GPIOB
#define T_MISO_PIN      GPIO_PIN_2
#define T_MOSI_PORT     GPIOF
#define T_MOSI_PIN      GPIO_PIN_11
#define T_PEN_PORT      GPIOB
#define T_PEN_PIN       GPIO_PIN_1

#define CS_LOW()        (T_CS_PORT->BSRR   = (uint32_t)T_CS_PIN << 16)
#define CS_HIGH()       (T_CS_PORT->BSRR   = (uint32_t)T_CS_PIN)
#define SCK_LOW()       (T_SCK_PORT->BSRR  = (uint32_t)T_SCK_PIN << 16)
#define SCK_HIGH()      (T_SCK_PORT->BSRR  = (uint32_t)T_SCK_PIN)
#define MOSI_LOW()      (T_MOSI_PORT->BSRR = (uint32_t)T_MOSI_PIN << 16)
#define MOSI_HIGH()     (T_MOSI_PORT->BSRR = (uint32_t)T_MOSI_PIN)
#define MISO_READ()     ((T_MISO_PORT->IDR & T_MISO_PIN) ? 1U : 0U)
#define PEN_DOWN()      ((T_PEN_PORT->IDR  & T_PEN_PIN)  ? 0U : 1U)

/* 原始值范围：一般 200~3900，个别屏偏一点也没关系，超界会被夹住 */
#define RAW_MIN         300U
#define RAW_MAX         3700U

/* 方向修正：先交换 XY 再按需翻转 */
#define TOUCH_SWAP_XY   1
#define TOUCH_INVERT_X  0
#define TOUCH_INVERT_Y  1

#define CMD_READ_X      0xD0U
#define CMD_READ_Y      0x90U

#define READ_TIMES      5U
#define LOST_VAL        1U
#define ERR_RANGE       90U

/*==============================================================================
 * 2. 调试计数
 *============================================================================*/
volatile uint32_t g_touch_pen_cnt = 0;
volatile uint32_t g_touch_ok_cnt  = 0;
volatile uint16_t g_touch_raw_x   = 0;
volatile uint16_t g_touch_raw_y   = 0;

/*==============================================================================
 * 3. 微秒延时（DWT 周期计数器，84MHz 下 84 个周期 = 1us）
 *============================================================================*/
static void touch_delay_us(uint32_t us)
{
    uint32_t start  = DWT->CYCCNT;
    uint32_t cycles = us * (SystemCoreClock / 1000000U);

    while ((DWT->CYCCNT - start) < cycles)
    {
    }
}

/*==============================================================================
 * 4. 初始化
 *============================================================================*/
void BSP_Touch_Init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();

    /* DWT 周期计数器，用于微秒级延时 */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;

    /* CS / SCK / MOSI：推挽输出，默认高 */
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_HIGH;

    g.Pin = T_CS_PIN;
    HAL_GPIO_Init(T_CS_PORT, &g);
    CS_HIGH();

    g.Pin = T_SCK_PIN;
    HAL_GPIO_Init(T_SCK_PORT, &g);
    SCK_LOW();

    g.Pin = T_MOSI_PIN;
    HAL_GPIO_Init(T_MOSI_PORT, &g);
    MOSI_LOW();

    /* MISO / PEN：上拉输入 */
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = GPIO_PULLUP;

    g.Pin = T_MISO_PIN;
    HAL_GPIO_Init(T_MISO_PORT, &g);

    g.Pin = T_PEN_PIN;
    HAL_GPIO_Init(T_PEN_PORT, &g);
}

/*==============================================================================
 * 5. 读一次 ADC
 *============================================================================*/
static uint16_t tp_read_ad(uint8_t cmd)
{
    uint16_t num = 0;
    uint8_t  i;

    SCK_LOW();
    MOSI_LOW();
    CS_LOW();

    /* 发 8 位命令，上升沿写入 */
    for (i = 0; i < 8U; i++)
    {
        if (cmd & 0x80U) MOSI_HIGH();
        else             MOSI_LOW();
        cmd = (uint8_t)(cmd << 1);

        touch_delay_us(1);
        SCK_HIGH();
        touch_delay_us(1);
        SCK_LOW();
    }

    /* ADS7846/XPT2046 转换时间最长 6us */
    touch_delay_us(6);

    /* 补一个时钟清 BUSY */
    SCK_LOW();
    touch_delay_us(1);
    SCK_HIGH();
    touch_delay_us(1);
    SCK_LOW();

    /* 读 16 位，只有高 12 位有效 */
    for (i = 0; i < 16U; i++)
    {
        num = (uint16_t)(num << 1);
        SCK_LOW();
        touch_delay_us(1);
        SCK_HIGH();
        if (MISO_READ()) num++;
    }

    num >>= 4;
    CS_HIGH();

    return num;
}

/* 读 5 次，去掉最大最小取平均 */
static uint16_t tp_read_xoy(uint8_t cmd)
{
    uint16_t buf[READ_TIMES];
    uint32_t sum = 0;
    uint8_t  i, j;

    for (i = 0; i < READ_TIMES; i++) buf[i] = tp_read_ad(cmd);

    for (i = 0; i < READ_TIMES - 1U; i++)
    {
        for (j = (uint8_t)(i + 1U); j < READ_TIMES; j++)
        {
            if (buf[i] > buf[j])
            {
                uint16_t t = buf[i];
                buf[i] = buf[j];
                buf[j] = t;
            }
        }
    }

    for (i = LOST_VAL; i < READ_TIMES - LOST_VAL; i++) sum += buf[i];

    return (uint16_t)(sum / (READ_TIMES - 2U * LOST_VAL));
}

/* 连读两遍，偏差 < ERR_RANGE 才认 */
static uint8_t tp_read_xy2(uint16_t *x, uint16_t *y)
{
    uint16_t x1, y1, x2, y2;
    uint16_t dx, dy;

    x1 = tp_read_xoy(CMD_READ_X);
    y1 = tp_read_xoy(CMD_READ_Y);
    x2 = tp_read_xoy(CMD_READ_X);
    y2 = tp_read_xoy(CMD_READ_Y);

    dx = (x1 > x2) ? (uint16_t)(x1 - x2) : (uint16_t)(x2 - x1);
    dy = (y1 > y2) ? (uint16_t)(y1 - y2) : (uint16_t)(y2 - y1);

    if (dx > ERR_RANGE || dy > ERR_RANGE) return 0U;

    *x = (uint16_t)((x1 + x2) / 2U);
    *y = (uint16_t)((y1 + y2) / 2U);

    g_touch_raw_x = *x;
    g_touch_raw_y = *y;
    return 1U;
}

/*==============================================================================
 * 6. 坐标映射
 *============================================================================*/
static uint16_t map_axis(uint16_t v, uint16_t out)
{
    int32_t t;

    if (v < RAW_MIN) v = RAW_MIN;
    if (v > RAW_MAX) v = RAW_MAX;

    t = ((int32_t)(v - RAW_MIN) * (int32_t)(out - 1U)) / (int32_t)(RAW_MAX - RAW_MIN);
    if (t < 0) t = 0;
    return (uint16_t)t;
}

/*==============================================================================
 * 7. 对外接口
 *============================================================================*/
uint8_t BSP_Touch_IsPressed(uint16_t *x, uint16_t *y)
{
    uint16_t rx, ry, sx, sy;

    if (!PEN_DOWN()) return 0U;

    g_touch_pen_cnt++;

    if (!tp_read_xy2(&rx, &ry)) return 0U;

    g_touch_ok_cnt++;

#if TOUCH_SWAP_XY
    sx = map_axis(ry, BSP_LCD_WIDTH);
    sy = map_axis(rx, BSP_LCD_HEIGHT);
#else
    sx = map_axis(rx, BSP_LCD_WIDTH);
    sy = map_axis(ry, BSP_LCD_HEIGHT);
#endif

#if TOUCH_INVERT_X
    sx = (uint16_t)(BSP_LCD_WIDTH - 1U - sx);
#endif
#if TOUCH_INVERT_Y
    sy = (uint16_t)(BSP_LCD_HEIGHT - 1U - sy);
#endif

    *x = sx;
    *y = sy;
    return 1U;
}

void BSP_Touch_ReadRaw(uint16_t *rx, uint16_t *ry)
{
    if (rx) *rx = g_touch_raw_x;
    if (ry) *ry = g_touch_raw_y;
}
