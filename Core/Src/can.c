/**
  ******************************************************************************
  * @file    can.c
  * @brief   This file provides code for the configuration
  *          of the CAN instances.
  ******************************************************************************
  * @attention
  *
  * <h2><center>&copy; Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.</center></h2>
  *
  * This software component is licensed by ST under Ultimate Liberty license
  * SLA0044, the "License"; You may not use this file except in compliance with
  * the License. You may obtain a copy of the License at:
  *                             www.st.com/SLA0044
  *
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "can.h"
#include "iwdg.h"

/* USER CODE BEGIN 0 */
/*
 * ---------- CAN 引脚：本板已按原理图确认 ----------
 * 板子：新款 STM32F407ZGT6 开发板（原理图：桌面\新款407ZGT6开发板原理图.pdf）
 *   U7 = TJA1050（VCC 接 5V）
 *     pin1 TXD <- PB9-CAN1-TX
 *     pin4 RXD -> PB8-CAN1-RX
 *     pin7 CANH / pin6 CANL -> 端子排 J4(J5)
 *     端子排定义：pin1 = CANL，pin2 = CANH，pin3 = 485A，pin4 = 485B
 *   PA11/PA12 是 USB_DM/DP，PD0/PD1 是 FSMC-D2/D3（LCD），都不能当 CAN 用
 *
 * 所以 CAN_PIN_SEL 固定 PB8/PB9。CAN_PIN_SCAN 默认关闭；
 * 如需诊断可改成 1，会依次听 PA11/PA12 和 PB8/PB9，串口打印 CANSCAN。
 * PB8/PB9 有数 = 总线通了；两组都 0 = 物理层问题（共地 / H-L 极性 / 终端电阻）
 */
#define CAN_PIN_PA11_12   0U
#define CAN_PIN_PB8_9     1U
#define CAN_PIN_COUNT     2U

#define CAN_PIN_SEL       CAN_PIN_PB8_9
#define CAN_PIN_SCAN      0   /* 新款板 CAN 固定 PB8/PB9，不做 PA11/PA12 扫描 */
static uint8_t  s_can_pin_sel = CAN_PIN_SEL;
static volatile uint32_t s_can_rx_raw = 0U;

/* 两组候选脚全部恢复成默认，切换候选前必须清干净 */
static void can_gpio_deinit_all(void)
{
    HAL_GPIO_DeInit(GPIOA, GPIO_PIN_11|GPIO_PIN_12);
    HAL_GPIO_DeInit(GPIOB, GPIO_PIN_8|GPIO_PIN_9);
}

/* 按 sel 把一组脚配成 CAN1_RX / CAN1_TX（AF9） */
static void can_gpio_init(uint8_t sel)
{
    GPIO_InitTypeDef g = {0};

    can_gpio_deinit_all();

    g.Mode      = GPIO_MODE_AF_PP;
    g.Pull      = GPIO_NOPULL;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF9_CAN1;

    if (sel == CAN_PIN_PB8_9)
    {
        __HAL_RCC_GPIOB_CLK_ENABLE();
        g.Pin = GPIO_PIN_8|GPIO_PIN_9;
        HAL_GPIO_Init(GPIOB, &g);
        g.Pin  = GPIO_PIN_8;              /* RX 上拉，避免悬空被读成显性 */
        g.Pull = GPIO_PULLUP;
        HAL_GPIO_Init(GPIOB, &g);
    }
    else
    {
        __HAL_RCC_GPIOA_CLK_ENABLE();
        g.Pin = GPIO_PIN_11|GPIO_PIN_12;
        HAL_GPIO_Init(GPIOA, &g);
        g.Pin  = GPIO_PIN_11;
        g.Pull = GPIO_PULLUP;
        HAL_GPIO_Init(GPIOA, &g);
    }
}
/* USER CODE END 0 */

CAN_HandleTypeDef hcan1;

/* CAN1 init function */
void MX_CAN1_Init(void)
{

  /* USER CODE BEGIN CAN1_Init 0 */

  /* USER CODE END CAN1_Init 0 */

  /* USER CODE BEGIN CAN1_Init 1 */

  /* USER CODE END CAN1_Init 1 */
  hcan1.Instance = CAN1;
  hcan1.Init.Prescaler = 7;
  hcan1.Init.Mode = CAN_MODE_NORMAL;
  hcan1.Init.SyncJumpWidth = CAN_SJW_1TQ;
  hcan1.Init.TimeSeg1 = CAN_BS1_9TQ;
  hcan1.Init.TimeSeg2 = CAN_BS2_2TQ;
  hcan1.Init.TimeTriggeredMode = DISABLE;
  hcan1.Init.AutoBusOff = ENABLE;
  hcan1.Init.AutoWakeUp = ENABLE;
  hcan1.Init.AutoRetransmission = DISABLE;
  hcan1.Init.ReceiveFifoLocked = ENABLE;
  hcan1.Init.TransmitFifoPriority = ENABLE;
  if (HAL_CAN_Init(&hcan1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN CAN1_Init 2 */

  /* USER CODE END CAN1_Init 2 */

}

void HAL_CAN_MspInit(CAN_HandleTypeDef* canHandle)
{

  if(canHandle->Instance==CAN1)
  {
  /* USER CODE BEGIN CAN1_MspInit 0 */

  /* USER CODE END CAN1_MspInit 0 */
    /* CAN1 clock enable */
    __HAL_RCC_CAN1_CLK_ENABLE();

    /* 引脚组由 s_can_pin_sel 决定（PA11/PA12 或 PB8/PB9） */
    can_gpio_init(s_can_pin_sel);

    /* CAN1 interrupt Init */
    HAL_NVIC_SetPriority(CAN1_TX_IRQn, 5, 0);
    HAL_NVIC_EnableIRQ(CAN1_TX_IRQn);
    HAL_NVIC_SetPriority(CAN1_RX0_IRQn, 5, 0);
    HAL_NVIC_EnableIRQ(CAN1_RX0_IRQn);
    HAL_NVIC_SetPriority(CAN1_RX1_IRQn, 5, 0);
    HAL_NVIC_EnableIRQ(CAN1_RX1_IRQn);
  /* USER CODE BEGIN CAN1_MspInit 1 */

  /* USER CODE END CAN1_MspInit 1 */
  }
}

void HAL_CAN_MspDeInit(CAN_HandleTypeDef* canHandle)
{

  if(canHandle->Instance==CAN1)
  {
  /* USER CODE BEGIN CAN1_MspDeInit 0 */

  /* USER CODE END CAN1_MspDeInit 0 */
    /* Peripheral clock disable */
    __HAL_RCC_CAN1_CLK_DISABLE();

    /* 两组候选脚都恢复默认，切换下一组之前要清干净 */
    can_gpio_deinit_all();

    /* CAN1 interrupt Deinit */
    HAL_NVIC_DisableIRQ(CAN1_TX_IRQn);
    HAL_NVIC_DisableIRQ(CAN1_RX0_IRQn);
    HAL_NVIC_DisableIRQ(CAN1_RX1_IRQn);
  /* USER CODE BEGIN CAN1_MspDeInit 1 */

  /* USER CODE END CAN1_MspDeInit 1 */
  }
}
/* USER CODE BEGIN 1 */

/* USER CODE END 1 */

/************************ (C) COPYRIGHT STMicroelectronics *****END OF FILE****/


/*==============================================================================
 * 应用层：CAN 收发（F103-A 0x200 / F103-B 0x201）
 * 注意：本段在 CubeMX 之外，重新生成代码不会覆盖（但也不会被管理）
 *============================================================================*/
VehicleData_t g_vehicle;

static volatile uint8_t s_app_rx_en = 1U;

void CAN_SetAppRx(uint8_t en)
{
    s_app_rx_en = en ? 1U : 0U;
}

void CAN_AppInit(void)
{
    CAN_FilterTypeDef f = {0};
    uint8_t i;
    uint8_t started = 0U;

    f.FilterBank           = 0;
    f.FilterMode           = CAN_FILTERMODE_IDMASK;
    f.FilterScale          = CAN_FILTERSCALE_32BIT;
    f.FilterIdHigh         = 0x0000;
    f.FilterIdLow          = 0x0000;
    f.FilterMaskIdHigh     = 0x0000;   /* 掩码全 0 = 全部接收 */
    f.FilterMaskIdLow      = 0x0000;
    f.FilterFIFOAssignment = CAN_RX_FIFO0;
    f.FilterActivation     = ENABLE;
    f.SlaveStartFilterBank = 14;

    /* 错误码（信息页 CAN 行的 err）：
     *   0 = 正常
     *   1 = 过滤器配置失败
     *   2 = 启动失败（5 次重试仍超时）
     *   3 = 接收中断挂载失败 */
    g_vehicle.err_cnt = 0U;

    if (HAL_CAN_ConfigFilter(&hcan1, &f) != HAL_OK)
    {
        g_vehicle.err_cnt = 1U;
        return;
    }

    /* TJA1040 上电、总线偏置都需要时间，第一次 HAL_CAN_Start 的 10ms 超时
     * 经常不够。而且 HAL 超时后会把 State 置成 TIMEOUT，直接再调 Start 会
     * 因为状态不是 READY 而立即失败，所以每轮先把 State 复位成 READY。 */
    for (i = 0; i < 5U; i++)
    {
        hcan1.State = HAL_CAN_STATE_READY;

        if (HAL_CAN_Start(&hcan1) == HAL_OK)
        {
            started = 1U;
            break;
        }
        HAL_Delay(20U);
    }

    if (!started)
    {
        g_vehicle.err_cnt = 2U;

        /* 有时 HAL 判超时了，但 CAN 其实已经退出初始化（INAK=0），
         * 这种情况补一下状态，中断仍可正常收数 */
        if ((CAN1->MSR & CAN_MSR_INAK) == 0U)
        {
            hcan1.State = HAL_CAN_STATE_LISTENING;
        }
    }

    /* 不管 Start 结果如何，接收中断一定要挂上：
     * 原代码在 Start 失败时直接 return，导致 IER 没使能，永远收不到帧 */
    if (HAL_CAN_ActivateNotification(&hcan1, CAN_IT_RX_FIFO0_MSG_PENDING) != HAL_OK)
    {
        if (g_vehicle.err_cnt == 0U) g_vehicle.err_cnt = 3U;
    }
}

/* CAN 接收中断：只解包，不做耗时操作 */
void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *hcan)
{
    CAN_RxHeaderTypeDef hdr;
    uint8_t d[8];

    s_can_rx_raw++;

    if (hcan->Instance != CAN1) return;
    if (HAL_CAN_GetRxMessage(hcan, CAN_RX_FIFO0, &hdr, d) != HAL_OK) return;
    if (hdr.IDE != CAN_ID_STD) return;

    switch (hdr.StdId)
    {
    case 0x200U:                                  /* F103-A：数据 */
        if (s_app_rx_en != 0U)
        {
            g_vehicle.speed = (uint16_t)(((uint16_t)d[0] << 8) | d[1]);
            g_vehicle.rpm   = (uint16_t)(((uint16_t)d[2] << 8) | d[3]);
            g_vehicle.temp  = (int16_t)((int8_t)d[4]);
        }
        g_vehicle.rx_200++;
        g_vehicle.last_tick = HAL_GetTick();
        break;

    case 0x201U:                                  /* F103-B：按键 */
        g_vehicle.keys = d[0];
        g_vehicle.rx_201++;
        g_vehicle.last_tick = HAL_GetTick();
        break;

    default:
        break;
    }
}

/*==============================================================================
 * 串口调试：每秒打印 CAN 寄存器与计数，并周期发 0x7FF 测试帧
 *   TXOK=OK  -> 总线有节点应答（接线和波特率都对）
 *   TXOK=NCK -> 没人应答（没接从机 / 线断 / 波特率不一致）
 *============================================================================*/
#if CAN_DEBUG_SERIAL
extern UART_HandleTypeDef huart1;

static char *can_hex32(char *p, uint32_t v)
{
    static const char hx[] = "0123456789ABCDEF";
    int8_t i;

    *p++ = '0';
    *p++ = 'x';
    for (i = 28; i >= 0; i -= 4)
    {
        *p++ = hx[(v >> (uint8_t)i) & 0x0FU];
    }
    return p;
}

static char *can_dec(char *p, uint32_t v)
{
    char tmp[12];
    uint8_t n = 0U;

    if (v == 0U) { *p++ = '0'; return p; }
    while (v > 0U) { tmp[n++] = (char)('0' + (v % 10U)); v /= 10U; }
    while (n > 0U) { *p++ = tmp[--n]; }
    return p;
}

void CAN_DebugTick(void)
{
    static uint32_t last_print = 0U;
    static uint32_t last_tx = 0U;
    uint32_t now = HAL_GetTick();
    char buf[192];
    char *p;

    if ((uint32_t)(now - last_print) < 1000U) return;
    last_print = now;

    if ((uint32_t)(now - last_tx) >= 3000U)
    {
        CAN_TxHeaderTypeDef h;
        uint32_t mb;
        uint8_t d[8] = { 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U };

        last_tx = now;
        h.StdId = 0x7FFU;
        h.ExtId = 0U;
        h.IDE = CAN_ID_STD;
        h.RTR = CAN_RTR_DATA;
        h.DLC = 8U;
        h.TransmitGlobalTime = DISABLE;
        if (HAL_CAN_GetTxMailboxesFreeLevel(&hcan1) > 0U)
        {
            (void)HAL_CAN_AddTxMessage(&hcan1, &h, d, &mb);
        }
    }

    p = buf;
    *p++ = 'C'; *p++ = 'A'; *p++ = 'N'; *p++ = ' ';
    *p++ = 'M'; *p++ = 'S'; *p++ = 'R'; *p++ = '=';
    p = can_hex32(p, CAN1->MSR);
    *p++ = ' '; *p++ = 'E'; *p++ = 'S'; *p++ = 'R'; *p++ = '=';
    p = can_hex32(p, CAN1->ESR);
    *p++ = ' '; *p++ = 'T'; *p++ = 'S'; *p++ = 'R'; *p++ = '=';
    p = can_hex32(p, CAN1->TSR);
    *p++ = ' '; *p++ = 'R'; *p++ = 'F'; *p++ = '0'; *p++ = '=';
    p = can_hex32(p, CAN1->RF0R);

    *p++ = ' '; *p++ = 'r'; *p++ = 'x'; *p++ = '2'; *p++ = '0'; *p++ = '0'; *p++ = '=';
    p = can_dec(p, g_vehicle.rx_200);
    *p++ = ' '; *p++ = 'r'; *p++ = 'x'; *p++ = '2'; *p++ = '0'; *p++ = '1'; *p++ = '=';
    p = can_dec(p, g_vehicle.rx_201);

    *p++ = ' '; *p++ = 'T'; *p++ = 'X'; *p++ = '=';
    if ((CAN1->TSR & 0x00000002U) != 0U)      /* TXOK0 */
    {
        *p++ = 'O'; *p++ = 'K';
    }
    else if ((CAN1->TSR & 0x00000004U) != 0U) /* ALST0 */
    {
        *p++ = 'N'; *p++ = 'C'; *p++ = 'K';
    }
    else
    {
        *p++ = '-'; *p++ = '-';
    }
    *p++ = '\r'; *p++ = '\n';

    (void)HAL_UART_Transmit(&huart1, (uint8_t *)buf, (uint16_t)(p - buf), 200U);
}
#endif

/*==============================================================================
 * CAN 引脚扫描：只收不发，每组候选各听 1.2 秒，数收到多少帧
 *   串口 USART1 115200 打印：
 *     CANSCAN PA11/PA12=12 PB8/PB9=0 USE=PA11/PA12
 *   两组都是 0 → 不是引脚问题，去查收发器供电 / S(STB) 脚 / 接线 / 终端电阻
 *============================================================================*/
#if CAN_PIN_SCAN

extern UART_HandleTypeDef huart1;

static const char *can_pin_name(uint8_t sel)
{
    return (sel == CAN_PIN_PB8_9) ? "PB8/PB9" : "PA11/PA12";
}

static uint16_t can_put(char *p, const char *s)
{
    uint16_t n = 0U;

    while (s[n] != '\0') { p[n] = s[n]; n++; }
    return n;
}

static uint16_t can_put_dec(char *p, uint32_t v)
{
    char t[10];
    uint8_t n = 0U, i;

    if (v == 0U) { p[0] = '0'; return 1U; }
    while ((v > 0U) && (n < 10U)) { t[n++] = (char)('0' + (uint8_t)(v % 10U)); v /= 10U; }
    for (i = 0U; i < n; i++) { p[i] = t[n - 1U - i]; }
    return (uint16_t)n;
}

/* 2.5s 看门狗不能断，分片喂狗 */
static void can_scan_wait(uint16_t ms)
{
    while (ms > 0U)
    {
        uint16_t step = (ms > 100U) ? 100U : ms;

        HAL_Delay(step);
        IWDG_Feed();
        ms = (uint16_t)(ms - step);
    }
}

uint8_t CAN_PinScan(void)
{
    CAN_FilterTypeDef f = {0};
    uint32_t hits[CAN_PIN_COUNT];
    uint8_t  i, best = CAN_PIN_SEL;
    uint32_t best_n = 0U;

    f.FilterBank           = 0U;
    f.FilterMode           = CAN_FILTERMODE_IDMASK;
    f.FilterScale          = CAN_FILTERSCALE_32BIT;
    f.FilterIdHigh         = 0U;
    f.FilterIdLow          = 0U;
    f.FilterMaskIdHigh     = 0U;
    f.FilterMaskIdLow      = 0U;
    f.FilterFIFOAssignment = CAN_RX_FIFO0;
    f.FilterActivation     = ENABLE;
    f.SlaveStartFilterBank = 14U;

    for (i = 0U; i < CAN_PIN_COUNT; i++)
    {
        uint32_t n0;

        hits[i] = 0U;
        s_can_pin_sel = i;

        hcan1.State = HAL_CAN_STATE_RESET;
        (void)HAL_CAN_DeInit(&hcan1);
        hcan1.State = HAL_CAN_STATE_RESET;   /* 保证下面 Init 会重新跑 MspInit */

        if (HAL_CAN_Init(&hcan1) == HAL_OK)
        {
            (void)HAL_CAN_ConfigFilter(&hcan1, &f);
            hcan1.State = HAL_CAN_STATE_READY;
            (void)HAL_CAN_Start(&hcan1);
            (void)HAL_CAN_ActivateNotification(&hcan1, CAN_IT_RX_FIFO0_MSG_PENDING);

            n0 = s_can_rx_raw;
            can_scan_wait(1200U);
            hits[i] = s_can_rx_raw - n0;

            (void)HAL_CAN_DeactivateNotification(&hcan1, CAN_IT_RX_FIFO0_MSG_PENDING);
        }

        if (hits[i] > best_n) { best_n = hits[i]; best = i; }
    }

    /* 用赢的那组重新初始化一次，后面 CAN_AppInit 只负责 filter + Start */
    s_can_pin_sel = best;
    hcan1.State = HAL_CAN_STATE_RESET;
    (void)HAL_CAN_DeInit(&hcan1);
    hcan1.State = HAL_CAN_STATE_RESET;
    (void)HAL_CAN_Init(&hcan1);

    {
        char buf[96];
        uint16_t len = 0U;

        len += can_put(buf + len, "CANSCAN ");
        for (i = 0U; i < CAN_PIN_COUNT; i++)
        {
            len += can_put(buf + len, can_pin_name(i));
            len += can_put(buf + len, "=");
            len += can_put_dec(buf + len, hits[i]);
            len += can_put(buf + len, " ");
        }
        len += can_put(buf + len, "USE=");
        len += can_put(buf + len, can_pin_name(best));
        if (best_n == 0U) { len += can_put(buf + len, " (NOFRAME)"); }
        len += can_put(buf + len, "\r\n");

        (void)HAL_UART_Transmit(&huart1, (uint8_t *)buf, len, 300U);
    }

    return best;
}

#else

uint8_t CAN_PinScan(void)
{
    s_can_pin_sel = CAN_PIN_SEL;
    return s_can_pin_sel;
}

#endif
