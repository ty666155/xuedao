/**
  ******************************************************************************
  * @file    bsp_beep.c
  * @brief   蜂鸣器驱动（当前板型 PB8 被 CAN_RX 占用，默认关闭）
  ******************************************************************************
  */
#include "bsp_beep.h"
#include "main.h"
#include "iwdg.h"

/* 本板（新款 407ZGT6）CAN 用 PB8/PB9，原蜂鸣器 PB8 冲突，先关闭 */
#define BSP_BEEP_ENABLE     0

#define BEEP_PORT           GPIOB
#define BEEP_PIN            GPIO_PIN_8
#define BEEP_ACTIVE_HIGH    1

#define BEEP_ON_MS          200U
#define BEEP_PERIOD_MS      1000U

#if BSP_BEEP_ENABLE
static uint8_t s_pattern = 0U;
static uint8_t s_on      = 0U;

static void beep_hw(uint8_t on)
{
#if BEEP_ACTIVE_HIGH
    HAL_GPIO_WritePin(BEEP_PORT, BEEP_PIN, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
#else
    HAL_GPIO_WritePin(BEEP_PORT, BEEP_PIN, on ? GPIO_PIN_RESET : GPIO_PIN_SET);
#endif
}
#endif

void BSP_Beep_Init(void)
{
#if BSP_BEEP_ENABLE
    GPIO_InitTypeDef g = {0};
    uint8_t i;

    __HAL_RCC_GPIOB_CLK_ENABLE();

    beep_hw(0);

    g.Pin   = BEEP_PIN;
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(BEEP_PORT, &g);

    for (i = 0; i < 2U; i++)
    {
        beep_hw(1);
        HAL_Delay(60U);
        beep_hw(0);
        HAL_Delay(90U);
        IWDG_Feed();
    }
#endif
}

void BSP_Beep_Set(uint8_t on)
{
#if BSP_BEEP_ENABLE
    s_on = on ? 1U : 0U;
    beep_hw(s_on);
#else
    (void)on;
#endif
}

void BSP_Beep_Pattern(uint8_t enable)
{
#if BSP_BEEP_ENABLE
    if (!enable)
    {
        s_pattern = 0U;
        if (s_on) BSP_Beep_Set(0U);
    }
    else
    {
        s_pattern = 1U;
    }
#else
    (void)enable;
#endif
}

void BSP_Beep_Task(void)
{
#if BSP_BEEP_ENABLE
    uint32_t phase;
    uint8_t  want;

    if (!s_pattern) return;

    phase = HAL_GetTick() % BEEP_PERIOD_MS;
    want  = (phase < BEEP_ON_MS) ? 1U : 0U;

    if (want != s_on)
    {
        s_on = want;
        beep_hw(want);
    }
#endif
}
