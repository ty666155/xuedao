/**
  ******************************************************************************
  * @file    bsp_key.c
  * @brief   板载按键驱动：GPIO 输入 + 15ms 消抖 + 长按连发
  *
  * 设计要点：
  *   1. 纯轮询，不使用 EXTI。按键量少，轮询最简单，也不会和 FREERTOS 抢中断优先级。
  *   2. 消抖用"连续 N 次采样一致"，不用 HAL_Delay，不阻塞 LVGL 任务。
  *   3. K1/K2 支持长按连发（按住 400ms 后每 90ms 发一次），调数值不用狂按。
  ******************************************************************************
  */
#include "bsp_key.h"
#include "main.h"

/*==============================================================================
 * 1. 引脚定义（按实际板子改这里即可）
 *============================================================================*/
#define K0_PORT     GPIOE
#define K0_PIN      GPIO_PIN_4
#define K1_PORT     GPIOE
#define K1_PIN      GPIO_PIN_3
#define K2_PORT     GPIOE
#define K2_PIN      GPIO_PIN_2
#define WK_PORT     GPIOA
#define WK_PIN      GPIO_PIN_0

#define K0_ACTIVE_LOW   1
#define K1_ACTIVE_LOW   1
#define K2_ACTIVE_LOW   1
#define WK_ACTIVE_LOW   0

/*==============================================================================
 * 2. 参数
 *============================================================================*/
#define KEY_DEBOUNCE_TICKS      3U      /* 3 次 × 5ms = 15ms */
#define KEY_REPEAT_DELAY_MS     400U    /* 按住多久开始连发 */
#define KEY_REPEAT_PERIOD_MS    90U     /* 连发间隔 */

typedef struct
{
    GPIO_TypeDef *port;
    uint16_t      pin;
    uint8_t       active_low;
    uint8_t       repeat;        /* 是否支持长按连发 */
    uint8_t       sample;        /* 最近一次原始采样（已换算成"按下=1"） */
    uint8_t       stable;        /* 消抖后的状态 */
    uint8_t       cnt;           /* 连续一致次数 */
    uint8_t       repeating;     /* 是否处于连发中 */
    uint32_t      next_repeat;   /* 下次连发时刻 */
} key_t;

static key_t s_keys[BSP_KEY_NUM] =
{
    { K0_PORT, K0_PIN, K0_ACTIVE_LOW, 0, 0, 0, 0, 0, 0 },
    { K1_PORT, K1_PIN, K1_ACTIVE_LOW, 1, 0, 0, 0, 0, 0 },
    { K2_PORT, K2_PIN, K2_ACTIVE_LOW, 1, 0, 0, 0, 0, 0 },
    { WK_PORT, WK_PIN, WK_ACTIVE_LOW, 0, 0, 0, 0, 0, 0 },
};

/*==============================================================================
 * 3. 初始化
 *============================================================================*/
void BSP_Key_Init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();

    /* K0/K1/K2：上拉输入，按下为低 */
    g.Pin  = K0_PIN | K1_PIN | K2_PIN;
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOE, &g);

    /* WK：下拉输入，按下为高 */
    g.Pin  = WK_PIN;
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = GPIO_PULLDOWN;
    HAL_GPIO_Init(GPIOA, &g);

    {
        uint8_t i;
        for (i = 0; i < BSP_KEY_NUM; i++)
        {
            s_keys[i].sample     = 0U;
            s_keys[i].stable     = 0U;
            s_keys[i].cnt        = 0U;
            s_keys[i].repeating  = 0U;
        }
    }
}

/*==============================================================================
 * 4. 扫描
 *============================================================================*/
uint8_t BSP_Key_Scan(void)
{
    uint32_t now = HAL_GetTick();
    uint8_t  i;
    uint8_t  event = 0U;

    for (i = 0; i < BSP_KEY_NUM; i++)
    {
        key_t  *k = &s_keys[i];
        uint8_t level;
        uint8_t pressed;

        level   = (HAL_GPIO_ReadPin(k->port, k->pin) == GPIO_PIN_SET) ? 1U : 0U;
        pressed = k->active_low ? (uint8_t)(level == 0U) : level;

        /* --- 消抖：连续 KEY_DEBOUNCE_TICKS 次一致才认 --- */
        if (pressed != k->sample)
        {
            k->sample = pressed;
            k->cnt    = 0U;
        }
        else if (k->cnt < KEY_DEBOUNCE_TICKS)
        {
            k->cnt++;
        }

        if ((k->cnt >= KEY_DEBOUNCE_TICKS) && (k->stable != k->sample))
        {
            k->stable = k->sample;

            if (k->stable)                  /* 按下沿 */
            {
                if (event == 0U) event = (uint8_t)(i + 1U);
                k->repeating = k->repeat;
                k->next_repeat = now + KEY_REPEAT_DELAY_MS;
            }
            else                            /* 松开 */
            {
                k->repeating = 0U;
            }
        }
        else if (k->stable && k->repeating && ((int32_t)(now - k->next_repeat) >= 0))
        {
            if (event == 0U) event = (uint8_t)(i + 1U);
            k->next_repeat = now + KEY_REPEAT_PERIOD_MS;
        }
    }

    return event;
}

uint8_t BSP_Key_IsDown(bsp_key_id_t key)
{
    if ((uint8_t)key >= BSP_KEY_NUM) return 0U;
    return s_keys[key].stable;
}
