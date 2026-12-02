/**
  ******************************************************************************
  * @file    bsp_esp8266.c
  * @brief   ESP8266 AT 驱动实现
  ******************************************************************************
  */
#include "bsp_esp8266.h"
#include "app_config.h"
#include "usart.h"
#include "main.h"
#include "iwdg.h"
#include <string.h>

/*==============================================================================
 * 1. 接收环形缓冲（USART3 中断逐字节写入）
 *============================================================================*/
#define RX_SIZE     4096U
#define IPD_SIZE    512U

static uint8_t  s_rx[RX_SIZE];
static volatile uint16_t s_head = 0U;
static volatile uint16_t s_tail = 0U;
static uint8_t  s_rx_byte;

/* ESP8266 走 USART3：PB10=TX / PB11=RX（原理图 W_TX/W_RX）
 * 注意：不是 USART6(PC6/PC7)，之前按交接文档接错了 */
UART_HandleTypeDef g_esp_uart;

UART_HandleTypeDef *ESP_GetUart(void)
{
    return &g_esp_uart;
}

static void esp_uart_init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_USART3_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    g.Pin       = GPIO_PIN_10 | GPIO_PIN_11;
    g.Mode      = GPIO_MODE_AF_PP;
    g.Pull      = GPIO_PULLUP;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF7_USART3;
    HAL_GPIO_Init(GPIOB, &g);

    g_esp_uart.Instance          = USART3;
    g_esp_uart.Init.BaudRate     = 115200;
    g_esp_uart.Init.WordLength   = UART_WORDLENGTH_8B;
    g_esp_uart.Init.StopBits     = UART_STOPBITS_1;
    g_esp_uart.Init.Parity       = UART_PARITY_NONE;
    g_esp_uart.Init.Mode         = UART_MODE_TX_RX;
    g_esp_uart.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    g_esp_uart.Init.OverSampling = UART_OVERSAMPLING_16;
    (void)HAL_UART_Init(&g_esp_uart);
}

static uint8_t  s_ipd[IPD_SIZE];
static uint16_t s_ipd_len = 0U;

static esp_state_t s_state = ESP_ST_OFF;
static uint32_t    s_tx_cnt = 0U;
static uint32_t    s_err_cnt = 0U;
static char        s_err[28] = "init";

/* 调试：最后一条 AT 指令与其原始回复（可用 J-Link 读） */
volatile char      g_at_cmd[48];
volatile char      g_at_resp[72];
volatile char      g_esp_scan[512];
char               g_tcp_diag[48];      /* CIPSTART 失败时模块的原始回复 */     /* 失败时抓一次 AT+CWLAP 结果 */
volatile uint32_t  g_esp_rx_bytes = 0;   /* 收到的字节总数（诊断用） */
volatile uint32_t  g_esp_baud = 115200;  /* 当前/最后成功的波特率 */
volatile uint8_t   g_esp_sniff[64];      /* 最近 64 字节（诊断抓包） */
volatile uint32_t  g_esp_sniff_w = 0;
char               g_esp_diag[32] = "----";   /* NO DATA / BOOTLOG / GARBAGE / ECHO / TEXT */

/*==============================================================================
 * 2. 环形缓冲工具
 *============================================================================*/
static uint16_t ring_count(void)
{
    return (uint16_t)((s_head + RX_SIZE - s_tail) % RX_SIZE);
}

static void ring_flush(void)
{
    s_tail = s_head;
}

static int ring_pop(uint8_t *b)
{
    if (s_tail == s_head) return 0;
    *b = s_rx[s_tail];
    s_tail = (uint16_t)((s_tail + 1U) % RX_SIZE);
    return 1;
}

static int ring_find(const char *needle)
{
    uint16_t n  = ring_count();
    uint16_t nl = (uint16_t)strlen(needle);
    uint16_t i;

    if ((nl == 0U) || (n < nl)) return 0;

    for (i = 0U; i + nl <= n; i++)
    {
        uint16_t k;
        for (k = 0U; k < nl; k++)
        {
            if (s_rx[(s_tail + i + k) % RX_SIZE] != (uint8_t)needle[k]) break;
        }
        if (k == nl) return 1;
    }
    return 0;
}

/*==============================================================================
 * 3. 中断回调
 *============================================================================*/
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance == USART3)
    {
        uint16_t next = (uint16_t)((s_head + 1U) % RX_SIZE);

        g_esp_rx_bytes++;
        g_esp_sniff[g_esp_sniff_w & 63U] = s_rx_byte;
        g_esp_sniff_w++;

        if (next != s_tail)              /* 满了就丢新字节，不覆盖旧数据 */
        {
            s_rx[s_head] = s_rx_byte;
            s_head = next;
        }
        (void)HAL_UART_Receive_IT(&g_esp_uart, &s_rx_byte, 1U);
    }
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance == USART3)
    {
        __HAL_UART_CLEAR_OREFLAG(huart);
        (void)HAL_UART_Receive_IT(&g_esp_uart, &s_rx_byte, 1U);
    }
}

/*==============================================================================
 * 4. AT 指令
 *============================================================================*/
static void uart_puts(const char *s)
{
    (void)HAL_UART_Transmit(&g_esp_uart, (uint8_t *)s, (uint16_t)strlen(s), 200U);
}

static void at_snapshot(const char *cmd)
{
    uint16_t n = ring_count();
    uint16_t i;
    uint8_t  k = 0U;

    while ((cmd[k] != 0) && (k < 47U)) { g_at_cmd[k] = cmd[k]; k++; }
    g_at_cmd[k] = 0;

    for (i = 0U; (i < n) && (i < 71U); i++)
    {
        g_at_resp[i] = (char)s_rx[(s_tail + i) % RX_SIZE];
    }
    g_at_resp[i] = 0;
}

static int at_cmd(const char *cmd, const char *expect, uint32_t timeout_ms)
{
    uint32_t t0;

    ring_flush();
    uart_puts(cmd);
    uart_puts("\r\n");

    t0 = HAL_GetTick();
    while ((HAL_GetTick() - t0) < timeout_ms)
    {
        if (ring_find(expect)) { at_snapshot(cmd); return 0; }
        if (ring_find("ERROR")) { at_snapshot(cmd); return -1; }
        HAL_Delay(5U);
    }
    at_snapshot(cmd);
    return -2;
}

static void set_err(const char *msg)
{
    uint8_t i = 0U;

    while ((msg[i] != 0) && (i < sizeof(s_err) - 1U))
    {
        s_err[i] = msg[i];
        i++;
    }
    s_err[i] = 0;
    s_err_cnt++;
}

/*==============================================================================
 * 5. 对外接口
 *============================================================================*/
void ESP_Init(void)
{
    s_head = 0U;
    s_tail = 0U;
    s_state = ESP_ST_OFF;
    s_err[0] = 0;

    esp_uart_init();

    /* USART3 的 NVIC 中断必须自己开：CubeMX 生成时没勾这个中断，
     * 只调 HAL_UART_Receive_IT 是不够的（CR1 的 RXNEIE 打开了但 NVIC 没开），
     * 表现就是收不到 AT 回复、USART3->SR 里 ORE 置位。 */
    HAL_NVIC_SetPriority(USART3_IRQn, 6U, 0U);
    HAL_NVIC_EnableIRQ(USART3_IRQn);

    (void)HAL_UART_Receive_IT(&g_esp_uart, &s_rx_byte, 1U);

    /* 上电先软复位一次：ESP-01S 跑久了 TCP 栈会卡死，CIPSTART 一直回 ERROR */
    {
        uint16_t waited;

        ring_flush();
        uart_puts("AT+RST\r\n");
        for (waited = 0U; waited < 4000U; waited += 100U)
        {
            HAL_Delay(100U);
            IWDG_Feed();
            if (ring_find("ready")) break;
        }
    }

    /* PC7(RX) 加上拉：模块 TX 没接或没上电时，悬空线会拾噪声（实测每秒几个随机字节），
     * 加上拉后空闲保持高电平，rx 计数不再乱涨，方便判断接线是否真的通了。
     * 模块正常驱动时上拉无影响。 */
    {
        GPIO_InitTypeDef g = {0};
        g.Pin       = GPIO_PIN_11;
        g.Mode      = GPIO_MODE_AF_PP;
        g.Pull      = GPIO_PULLUP;
        g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
        g.Alternate = GPIO_AF7_USART3;
        HAL_GPIO_Init(GPIOB, &g);
    }
}

static uint8_t esp_autobaud(void)
{
    static const uint32_t bauds[] = { 115200U, 9600U, 19200U, 38400U, 74880U, 57600U, 230400U };
    uint8_t i;

    for (i = 0; i < (uint8_t)(sizeof(bauds) / sizeof(bauds[0])); i++)
    {
        g_esp_uart.Init.BaudRate = bauds[i];

        if (HAL_UART_Init(&g_esp_uart) != HAL_OK) continue;

        /* HAL_UART_Init 会复位 UART 状态，必须重新挂接收 */
        s_head = 0U;
        s_tail = 0U;
        (void)HAL_UART_Receive_IT(&g_esp_uart, &s_rx_byte, 1U);

        if (at_cmd("AT", "OK", 800U) == 0)
        {
            g_esp_baud = bauds[i];
            return 1U;
        }
    }

    return 0U;
}

/* 失败时把收到的字节分个类，显示在信息页，不看串口也能判断 */
static void esp_classify(void)
{
    uint16_t n = ring_count();
    uint16_t i;
    uint16_t total = 0U;
    uint16_t printable = 0U;
    uint8_t  c;

    for (i = 0U; i < n; i++)
    {
        c = s_rx[(uint16_t)((s_tail + i) % RX_SIZE)];
        total++;
        if ((c >= 0x20U) && (c < 0x7FU)) printable++;
    }

    if (total == 0U)
    {
        strcpy(g_esp_diag, "NO DATA");
        return;
    }
    if (ring_find("ets "))
    {
        strcpy(g_esp_diag, "BOOTLOG");
        return;
    }
    if ((printable * 100U / total) >= 70U)
    {
        if (ring_find("AT"))
        {
            strcpy(g_esp_diag, "ECHO");
            return;
        }
        strcpy(g_esp_diag, "TEXT");
        return;
    }
    strcpy(g_esp_diag, "GARBAGE");
}

/* CWJAP 失败时解析模块返回的 "+CWJAP:<code>"：1 超时 2 密码错 3 找不到AP 4 连接失败 */
static void esp_wifi_classify(void)
{
    uint16_t n = ring_count();
    uint16_t i;

    strcpy(g_esp_diag, "WIFI?");
    for (i = 0U; (i + 8U) <= n; i++)
    {
        if ((s_rx[(uint16_t)((s_tail + i) % RX_SIZE)]      == '+') &&
            (s_rx[(uint16_t)((s_tail + i + 1U) % RX_SIZE)] == 'C') &&
            (s_rx[(uint16_t)((s_tail + i + 2U) % RX_SIZE)] == 'W') &&
            (s_rx[(uint16_t)((s_tail + i + 3U) % RX_SIZE)] == 'J') &&
            (s_rx[(uint16_t)((s_tail + i + 4U) % RX_SIZE)] == 'A') &&
            (s_rx[(uint16_t)((s_tail + i + 5U) % RX_SIZE)] == 'P') &&
            (s_rx[(uint16_t)((s_tail + i + 6U) % RX_SIZE)] == ':') &&
            (s_rx[(uint16_t)((s_tail + i + 7U) % RX_SIZE)] >= '0') &&
            (s_rx[(uint16_t)((s_tail + i + 7U) % RX_SIZE)] <= '9'))
        {
            g_esp_diag[0] = 'W'; g_esp_diag[1] = 'I'; g_esp_diag[2] = 'F';
            g_esp_diag[3] = 'I';
            g_esp_diag[4] = (char)s_rx[(uint16_t)((s_tail + i + 7U) % RX_SIZE)];
            g_esp_diag[5] = 0;

            /* 找不到 AP 时，把当前配置的 SSID 也带出来，方便对照是不是写错了 */
            if (g_esp_diag[4] == '3')
            {
                const char *s = CFG_WIFI_SSID;
                uint8_t k = 5U;

                g_esp_diag[k++] = ' ';
                /* 按 UTF-8 边界拷贝，避免截断半个汉字显示成方框 */
                while ((*s != 0) && (k < (uint8_t)(sizeof(g_esp_diag) - 1U)))
                {
                    uint8_t len = 1U;

                    if (((uint8_t)*s & 0xE0U) == 0xC0U)      len = 2U;
                    else if (((uint8_t)*s & 0xF0U) == 0xE0U) len = 3U;
                    else if (((uint8_t)*s & 0xF8U) == 0xF0U) len = 4U;

                    if ((uint16_t)(k + len) > (uint16_t)(sizeof(g_esp_diag) - 1U)) break;

                    memcpy(&g_esp_diag[k], s, len);
                    k = (uint8_t)(k + len);
                    s += len;
                }
                g_esp_diag[k] = 0;
            }
            return;
        }
    }
}

void esp_snapshot_ring(char *out, uint16_t max);   /* 定义在后面 */

/* CIPSTART：连 host:port，等 CONNECT。返回 1=成功 -1=ERROR -2=超时 */
static int8_t esp_cipstart(const char *host, uint16_t port)
{
    char cmd[96];
    char portstr[8];
    int r;

    strcpy(cmd, "AT+CIPSTART=\"TCP\",\"");
    strncat(cmd, host, sizeof(cmd) - strlen(cmd) - 12U);
    strcat(cmd, "\",");
    portstr[0] = (char)('0' + (uint16_t)(port / 1000U) % 10U);
    portstr[1] = (char)('0' + (uint16_t)(port / 100U) % 10U);
    portstr[2] = (char)('0' + (uint16_t)(port / 10U) % 10U);
    portstr[3] = (char)('0' + (uint16_t)(port % 10U));
    portstr[4] = 0;
    strcat(cmd, portstr);   /* 端口后面不要再加引号：AT+CIPSTART="TCP","host",1883 */

    (void)at_cmd("AT+CIPCLOSE", "OK", 800U);   /* 清掉上一次可能残留的连接 */

    r = at_cmd(cmd, "CONNECT", 15000U);
    if (r == 0)  return (int8_t)1;
    esp_snapshot_ring(g_tcp_diag, (uint16_t)sizeof(g_tcp_diag));
    if (r == -1) return (int8_t)-1;
    return (int8_t)-2;
}

/* 从 +CIPDOMAIN: 后面把 IP 抠出来 */
static uint8_t esp_take_ip(char *ip, uint16_t max)
{
    uint16_t n = ring_count();
    uint16_t i, k = 0U;
    uint8_t on = 0U;

    ip[0] = 0;
    for (i = 0U; i < n; i++)
    {
        uint8_t c = s_rx[(uint16_t)((s_tail + i) % RX_SIZE)];

        if (on == 0U)
        {
            if (c == ':') on = 1U;
            continue;
        }
        if (((c >= '0') && (c <= '9')) || (c == '.'))
        {
            if (k < (uint16_t)(max - 1U)) ip[k++] = (char)c;
        }
        else if (k > 0U)
        {
            break;
        }
    }
    ip[k] = 0;
    return (k >= 7U) ? 1U : 0U;
}

/* 用 AT+CIPDOMAIN 解析域名（有的老固件不接受 CIPSTART 用域名） */
static uint8_t esp_resolve(const char *host, char *ip, uint16_t max)
{
    char cmd[80];
    uint16_t waited;

    strcpy(cmd, "AT+CIPDOMAIN=\"");
    strncat(cmd, host, sizeof(cmd) - 18U);
    strcat(cmd, "\"");

    ring_flush();
    uart_puts(cmd);
    uart_puts("\r\n");

    for (waited = 0U; waited < 6000U; waited += 100U)
    {
        HAL_Delay(100U);
        IWDG_Feed();
        if (ring_find("+CIPDOMAIN:")) return esp_take_ip(ip, max);
        if (ring_find("ERROR"))       break;
    }
    return 0U;
}

/* 把 ring 里最近的可打印内容抄到 out，用于把模块原话显示在屏幕上 */
static void esp_snapshot_ring(char *out, uint16_t max)
{
    uint16_t n = ring_count();
    uint16_t i, k = 0U;

    for (i = 0U; (i < n) && (k < (uint16_t)(max - 1U)); i++)
    {
        uint8_t c = s_rx[(uint16_t)((s_tail + i) % RX_SIZE)];

        if ((c >= 0x20U) && (c < 0x7FU)) out[k++] = (char)c;
    }
    out[k] = 0;
    if (k == 0U) strcpy(out, "no-resp");
}

/* 先按域名连；失败就解析成 IP 再连一次 */
static int8_t esp_conn(const char *host, uint16_t port)
{
    char ip[20];
    int8_t r = esp_cipstart(host, port);

    if (r > 0) return r;
    if (esp_resolve(host, ip, sizeof(ip)))
    {
        return esp_cipstart(ip, port);
    }
    return r;
}

/* CWJAP 回了 OK 不代表 DHCP 完成，等拿到真实 IP 再连 TCP */
static uint8_t esp_wait_ip(void)
{
    uint8_t i;

    for (i = 0U; i < 10U; i++)
    {
        if (at_cmd("AT+CIFSR", "STAIP", 1500U) == 0)
        {
            if (!ring_find("0.0.0.0"))
            {
                return 1U;
            }
        }
        HAL_Delay(1000U);
        IWDG_Feed();
    }
    return 0U;
}

uint8_t ESP_Connect(void)
{
    char cmd[160];
    char ssid[64];
    uint8_t tries;

    s_state = ESP_ST_AT;
    ring_flush();

    /* 先用上次成功的波特率（没有就用 115200） */
    if (g_esp_uart.Init.BaudRate != g_esp_baud)
    {
        g_esp_uart.Init.BaudRate = g_esp_baud;
        (void)HAL_UART_Init(&g_esp_uart);
        (void)HAL_UART_Receive_IT(&g_esp_uart, &s_rx_byte, 1U);
    }

    /* 连发 3 次 AT：有些模块上电后第一条会丢 */
    for (tries = 0U; tries < 3U; tries++)
    {
        if (at_cmd("AT", "OK", 600U) == 0) break;
        HAL_Delay(100U);
    }

    if (tries >= 3U)
    {
        /* 换波特率再试一轮（有些模块出厂是 9600 / 19200 / 74880） */
        if (!esp_autobaud())
        {
            esp_classify();
            set_err("AT TIMEOUT");
            s_state = ESP_ST_ERROR;
            return 0U;
        }
    }

    (void)at_cmd("ATE0", "OK", 500U);

    s_state = ESP_ST_WIFI;
    if (at_cmd("AT+CWMODE=1", "OK", 1500U) != 0)
    {
        set_err("CWMODE");
        s_state = ESP_ST_ERROR;
        return 0U;
    }

    /* AT+CWJAP="ssid","pass" */
    strcpy(cmd, "AT+CWJAP=\"");
    strncpy(ssid, CFG_WIFI_SSID, sizeof(ssid) - 1U);
    ssid[sizeof(ssid) - 1U] = 0;
    strcat(cmd, ssid);
    strcat(cmd, "\",\"");
    strncat(cmd, CFG_WIFI_PASS, sizeof(cmd) - strlen(cmd) - 3U);
    strcat(cmd, "\"");

    if (at_cmd(cmd, "OK", 30000U) != 0)
    {
        uint16_t n, i, k = 0U;

        /* 先把 CWJAP 的错误码解析出来：WIFI1 超时 / WIFI2 密码错 / WIFI3 找不到AP / WIFI4 连接失败 */
        esp_wifi_classify();

        /* 上一次 CWJAP 可能还在跑，先取消，避免下一条指令回 busy/ERROR */
        (void)at_cmd("AT+CWQAP", "OK", 2000U);

        /* 定向扫这个 SSID，结果留给 J-Link 读（不依赖串口） */
        {
            char scan_cmd[64];

            strcpy(scan_cmd, "AT+CWLAP=\"");
            strncat(scan_cmd, CFG_WIFI_SSID, sizeof(scan_cmd) - 12U);
            strcat(scan_cmd, "\"");

            ring_flush();
            uart_puts(scan_cmd);
            uart_puts("\r\n");
            HAL_Delay(8000U);
            IWDG_Feed();
        }
        n = ring_count();
        for (i = 0U; (i < n) && (k < sizeof(g_esp_scan) - 1U); i++)
        {
            g_esp_scan[k++] = (char)s_rx[(s_tail + i) % RX_SIZE];
        }
        g_esp_scan[k] = 0;

        set_err("WIFI");
        s_state = ESP_ST_ERROR;
        return 0U;
    }

    /* 等 DHCP 拿到 IP：CWJAP 的 OK 不等于已经有 IP */
    if (!esp_wait_ip())
    {
        strcpy(g_esp_diag, "NO IP");
        set_err("WIFI");
        s_state = ESP_ST_ERROR;
        return 0U;
    }

    for (tries = 0U; tries < 3U; tries++)
    {
        if (at_cmd("AT+CIPMUX=0", "OK", 1500U) == 0) break;
        HAL_Delay(200U);
    }
    if (tries >= 3U)
    {
        strcpy(g_esp_diag, "MUXERR");
        set_err("TCP");
        s_state = ESP_ST_ERROR;
        return 0U;
    }

    /* 退出透传、关掉残留连接、设成单连接；任何一步残留都会让 CIPSTART 直接 ERROR */
    (void)at_cmd("AT+CIPMODE=0", "OK", 1000U);
    (void)at_cmd("AT+CIPCLOSE", "OK", 1000U);
    (void)at_cmd("AT+CIPCLOSE=0", "OK", 1000U);
    HAL_Delay(300U);

    s_state = ESP_ST_TCP;

    /* 连两次：刚拿到 IP 时第一次经常失败 */
    {
        int8_t r = esp_conn(CFG_MQTT_HOST, CFG_MQTT_PORT);

        if (r <= 0)
        {
            /* 再单独测一次 PING：区分“网络不通”和“TCP 栈坏了” */
            ring_flush();
            uart_puts("AT+PING=\"223.5.5.5\"\r\n");
            HAL_Delay(3000U);
            IWDG_Feed();

            if (ring_find("+PING:"))
            {
                char dip[20];

                strcpy(g_esp_diag, "PINGOK");
                if (esp_resolve("www.baidu.com", dip, sizeof(dip)))
                {
                    strcat(g_esp_diag, " RESOK");
                }
                else
                {
                    strcat(g_esp_diag, " RESNO");
                }
            }
            else if (ring_find("ERROR"))
            {
                /* 有的固件不支持 PING，退回显示 CIPSTART 原话 */
                esp_snapshot_ring(g_esp_diag, (uint16_t)sizeof(g_esp_diag));
            }
            else
            {
                strcpy(g_esp_diag, "PING NO");
            }

            set_err("TCP");
            s_state = ESP_ST_ERROR;
            return 0U;
        }
    }

    s_err[0] = 0;
    return 1U;
}

uint8_t ESP_TcpSend(const uint8_t *d, uint16_t n)
{
    char cmd[24];
    uint32_t t0;

    if ((s_state != ESP_ST_TCP) && (s_state != ESP_ST_AT)) return 0U;
    if (n == 0U) return 1U;

    ring_flush();
    strcpy(cmd, "AT+CIPSEND=");
    {
        char num[8];
        uint8_t k = 0U;
        uint16_t v = n;
        num[k++] = (char)('0' + (v / 100U) % 10U);
        num[k++] = (char)('0' + (v / 10U) % 10U);
        num[k++] = (char)('0' + v % 10U);
        num[k] = 0;
        strcat(cmd, num);
    }

    if (at_cmd(cmd, ">", 800U) != 0) return 0U;

    (void)HAL_UART_Transmit(&g_esp_uart, (uint8_t *)d, n, 1500U);

    t0 = HAL_GetTick();
    while ((HAL_GetTick() - t0) < 600U)
    {
        if (ring_find("SEND OK")) { s_tx_cnt++; return 1U; }
        if (ring_find("ERROR"))   return 0U;
        HAL_Delay(5U);
    }
    return 0U;
}

/* 取环里第 i 个字节但不消费：UART 是字节中断，一帧 +IPD 常常分几次才收全，
   所以必须先"看"到整帧收齐，再动 s_tail。 */
static uint8_t ring_at(uint16_t i)
{
    return s_rx[(uint16_t)((s_tail + i) % RX_SIZE)];
}

static void ring_drop(uint16_t n)
{
    uint16_t cnt = ring_count();

    if (n > cnt) n = cnt;
    s_tail = (uint16_t)((s_tail + n) % RX_SIZE);
}

/* 只在整帧到齐后才消费。原来是"边收边 pop"：UART 半帧到达时帧尾会残留，
   下一次 ring_skip_to("+IPD,") 把它当垃圾丢掉，MQTT 流从此错位，
   OTA 就报 ERR -1 HEX（payload 里混进了 "+IPD," 之类的非 hex 字符）。 */
void ESP_Poll(void)
{
    uint16_t n, i, body, keep;
    uint32_t len;
    uint8_t  c, colon;

    if (ring_find("CLOSED"))
    {
        s_state = ESP_ST_ERROR;
        set_err("CLOSED");
        return;
    }

    if (s_ipd_len >= IPD_SIZE) return;      /* 上层还没取走，先别覆盖 */

    n = ring_count();

    /* 1. 找 "+IPD,"：前面的杂字节丢掉，但末尾 4 字节可能是半个帧头，要留着 */
    for (i = 0U; (uint16_t)(i + 5U) <= n; i++)
    {
        if ((ring_at(i) == '+') && (ring_at(i + 1U) == 'I') &&
            (ring_at(i + 2U) == 'P') && (ring_at(i + 3U) == 'D') &&
            (ring_at(i + 4U) == ','))
        {
            break;
        }
    }
    if ((uint16_t)(i + 5U) > n)
    {
        if (n > 4U) ring_drop((uint16_t)(n - 4U));
        return;
    }
    if (i > 0U)
    {
        ring_drop(i);
        n = (uint16_t)(n - i);
    }

    /* 2. 解析 "<len>:"；长度和冒号没收全就整帧不动，等下次 */
    len = 0U;
    colon = 0U;
    body = 5U;
    for (; body < n; body++)
    {
        c = ring_at(body);
        if (c == ':') { body++; colon = 1U; break; }
        if ((c < '0') || (c > '9')) { ring_drop(1U); return; }
        len = len * 10U + (uint32_t)(c - '0');
        if (len > 65535U) { ring_drop(1U); return; }
    }
    if (colon == 0U) return;

    /* 3. 帧体没收全也不能动 s_tail，否则这一帧的尾巴就永远丢了 */
    if ((uint32_t)(n - body) < len) return;

    keep = (len > IPD_SIZE) ? (uint16_t)IPD_SIZE : (uint16_t)len;
    ring_drop(body);
    for (i = 0U; i < keep; i++) (void)ring_pop(&s_ipd[i]);
    s_ipd_len = keep;
    if (len > IPD_SIZE) ring_drop((uint16_t)(len - IPD_SIZE));
}


int16_t ESP_Read(uint8_t *buf, uint16_t max)
{
    uint16_t n;

    if (s_ipd_len == 0U) return -1;

    n = s_ipd_len;
    if (n > max) n = max;
    memcpy(buf, s_ipd, n);
    s_ipd_len = 0U;
    return (int16_t)n;
}

void ESP_Close(void)
{
    (void)at_cmd("AT+CIPCLOSE", "OK", 1000U);
    s_state = ESP_ST_OFF;
}

void ESP_Bridge(void)
{
    uint8_t c;
    static const char msg[] = "\r\n[ESP BRIDGE] USART1 <-> USART3 @115200, type AT\r\n";

    (void)HAL_UART_Transmit(&huart1, (uint8_t *)msg, (uint16_t)(sizeof(msg) - 1U), 200U);

    for (;;)
    {
        if ((USART1->SR & USART_SR_RXNE) != 0U)
        {
            c = (uint8_t)(USART1->DR & 0xFFU);
            while ((USART3->SR & USART_SR_TXE) == 0U) { }
            USART3->DR = c;
        }

        if ((USART3->SR & USART_SR_RXNE) != 0U)
        {
            c = (uint8_t)(USART3->DR & 0xFFU);
            while ((USART1->SR & USART_SR_TXE) == 0U) { }
            USART1->DR = c;
        }

        IWDG_Feed();
    }
}

esp_state_t ESP_GetState(void)          { return s_state; }
const char *ESP_GetErr(void)            { return s_err; }
uint32_t    ESP_GetTxCount(void)        { return s_tx_cnt; }
uint32_t    ESP_GetErrCount(void)       { return s_err_cnt; }

/*==============================================================================
 * 7. 上电诊断（ESP_DIAG_MODE=1 时由 main 调用）
 *    只走 USART1，不依赖界面和 RTOS；跑完自动恢复 115200
 *============================================================================*/
static void diag_puts(const char *s)
{
    (void)HAL_UART_Transmit(&huart1, (uint8_t *)s, (uint16_t)strlen(s), 200U);
}

static void diag_hex8(uint8_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    char b[3];

    b[0] = hex[(v >> 4) & 0x0FU];
    b[1] = hex[v & 0x0FU];
    b[2] = 0;
    diag_puts(b);
}

static void diag_hex32(uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    int8_t i;
    char b[11];

    b[0] = '0';
    b[1] = 'x';
    for (i = 0; i < 8; i++)
    {
        b[2 + i] = hex[(v >> (28 - i * 4)) & 0x0FU];
    }
    b[10] = 0;
    diag_puts(b);
}

static void diag_dec(uint32_t v)
{
    char b[11];
    int8_t i = 10;

    b[10] = 0;
    if (v == 0U) { diag_puts("0"); return; }
    while ((v > 0U) && (i > 0))
    {
        b[--i] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    diag_puts(&b[i]);
}

void ESP_Diag(void)
{
    static const uint32_t bauds[] = { 115200U, 9600U, 74880U, 57600U, 19200U };
    uint8_t  i, k, b;
    uint8_t  found = 0U;
    uint32_t total0, before, waited;

    diag_puts("\r\n===== ESP8266 DIAG =====\r\n");

    ESP_Init();                    /* 开 NVIC + 挂接收中断 */
    IWDG_Feed();
    total0 = g_esp_rx_bytes;

    diag_puts("USART3 CR1="); diag_hex32(USART3->CR1);
    diag_puts("  BRR=");      diag_hex32(USART3->BRR);
    diag_puts("\r\nNVIC(USART3)=");
    if ((NVIC->ISER[(uint32_t)USART3_IRQn >> 5] & (1UL << ((uint32_t)USART3_IRQn & 0x1FU))) != 0U)
    {
        diag_puts("on");
    }
    else
    {
        diag_puts("OFF");
    }
    diag_puts("\r\n");

    /* 1) 静默 1 秒：不发任何东西，看模块是否自己吐字节 */
    before = g_esp_rx_bytes;
    for (i = 0U; i < 20U; i++)
    {
        HAL_Delay(50U);
        IWDG_Feed();
    }
    diag_puts("idle 1s bytes: ");
    diag_dec(g_esp_rx_bytes - before);
    diag_puts("\r\n");

    /* 2) 逐个波特率发 AT */
    for (i = 0U; i < (uint8_t)(sizeof(bauds) / sizeof(bauds[0])); i++)
    {
        g_esp_uart.Init.BaudRate = bauds[i];
        if (HAL_UART_Init(&g_esp_uart) != HAL_OK)
        {
            diag_puts("UART re-init fail\r\n");
            break;
        }

        ring_flush();
        (void)HAL_UART_Receive_IT(&g_esp_uart, &s_rx_byte, 1U);

        uart_puts("AT\r\n");

        before = g_esp_rx_bytes;
        found  = 0U;
        for (waited = 0U; waited < 1200U; waited += 50U)
        {
            HAL_Delay(50U);
            IWDG_Feed();
            if (ring_find("OK"))    { found = 1U; break; }
            if (ring_find("ERROR")) { break; }
        }

        diag_puts("baud ");
        diag_dec(bauds[i]);
        diag_puts(": rx+");
        diag_dec(g_esp_rx_bytes - before);
        diag_puts(found ? "  -> OK\r\n" : "  -> no OK\r\n");

        if (found)
        {
            g_esp_baud = bauds[i];
            break;
        }
    }

    /* 3) 最近 64 字节（按时间顺序，从最旧的开始） */
    diag_puts("sniff: ");
    b = (uint8_t)(g_esp_sniff_w & 63U);
    for (k = 0U; k < 64U; k++)
    {
        diag_hex8(g_esp_sniff[(uint8_t)((b + k) & 63U)]);
        diag_puts(((k & 15U) == 15U) ? "\r\n       " : " ");
    }
    diag_puts("\r\n");

    /* 4) 结论 */
    if (found)
    {
        diag_puts("VERDICT: AT OK -> USART3 and module fine, check WiFi SSID/password\r\n");
    }
    else if (g_esp_rx_bytes == total0)
    {
        diag_puts("VERDICT: no bytes at all -> module power / TX wiring\r\n");
    }
    else
    {
        diag_puts("VERDICT: bytes but no OK -> baud mismatch or non-AT firmware (see sniff)\r\n");
    }

    /* 恢复 115200，交还给 cloud 任务 */
    g_esp_uart.Init.BaudRate = 115200U;
    (void)HAL_UART_Init(&g_esp_uart);
    ring_flush();
    (void)HAL_UART_Receive_IT(&g_esp_uart, &s_rx_byte, 1U);
    IWDG_Feed();
    diag_puts("===== DIAG END =====\r\n\r\n");
}
