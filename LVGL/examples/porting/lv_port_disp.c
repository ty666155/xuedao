/**
  ******************************************************************************
  * @file    lv_port_disp.c
  * @brief   LVGL 8.3 显示移植 —— ILI9341 + FSMC 16 位并口
  *
  * 结构与 D:\led原码\20260707_PORTRAIT_LCD_TOUCH_TEST\LVGL\porting\lv_port_disp.c
  * 一致：单缓冲 + 局部刷新，flush 回调一次把整块矩形交给 BSP_LCD_ColorFill。
  *
  * 分辨率、缓冲行数在 lvgl_app_config.h 里改，本文件不用动。
  ******************************************************************************
  */
#include "lv_port_disp.h"
#include "lvgl_app_config.h"
#include "bsp_lcd.h"

/*==============================================================================
 * 1. 静态变量
 *============================================================================*/
static lv_disp_draw_buf_t disp_draw_buf;
static lv_disp_drv_t      disp_drv;

/* 缓冲区必须 4 字节对齐；放在普通 SRAM（不要放 CCM，DMA 访问不到）
 * 大小 = MY_SCREEN_W * DISP_BUF_LINES * 2 字节 */
#define DISP_BUF_PX   (MY_SCREEN_W * DISP_BUF_LINES)

static lv_color_t buf_1[DISP_BUF_PX] __attribute__((aligned(4)));

/* 刷屏计数（调试用）：用 J-Link 直接读这两个变量，就能确认 LVGL 是否
 * 真的把像素推到屏上，而不是只跑了定时器 */
volatile uint32_t g_lcd_flush_cnt = 0;
volatile uint32_t g_lcd_flush_px  = 0;

/*==============================================================================
 * 2. 刷屏回调
 *============================================================================*/
static void disp_flush(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p)
{
    lv_coord_t x1 = area->x1;
    lv_coord_t y1 = area->y1;
    lv_coord_t x2 = area->x2;
    lv_coord_t y2 = area->y2;
    const lv_coord_t w = lv_area_get_width(area);

    /* 防御性裁剪：LVGL 正常不会越界，但一旦越界会把 GRAM 写花 */
    if (x2 < 0 || y2 < 0 || x1 >= MY_SCREEN_W || y1 >= MY_SCREEN_H)
    {
        lv_disp_flush_ready(drv);
        return;
    }
    if (x1 < 0) { color_p += (-x1); x1 = 0; }
    if (y1 < 0) { color_p += (-y1) * w; y1 = 0; }
    if (x2 > MY_SCREEN_W - 1) x2 = MY_SCREEN_W - 1;
    if (y2 > MY_SCREEN_H - 1) y2 = MY_SCREEN_H - 1;

    /* 一次设窗口 + 连续写像素：坐标只发一次，比逐点画快一个数量级 */
    BSP_LCD_ColorFill((uint16_t)x1, (uint16_t)y1,
                      (uint16_t)x2, (uint16_t)y2,
                      (const uint16_t *)color_p);

    g_lcd_flush_cnt++;
    g_lcd_flush_px += (uint32_t)(x2 - x1 + 1) * (uint32_t)(y2 - y1 + 1);

    /* 必须调用。忘了它 → 界面只显示第一帧，之后再也不刷新 */
    lv_disp_flush_ready(drv);
}

/*==============================================================================
 * 3. 注册显示设备
 *============================================================================*/
void lv_port_disp_init(void)
{
    lv_disp_draw_buf_init(&disp_draw_buf, buf_1, NULL, DISP_BUF_PX);

    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res  = MY_SCREEN_W;
    disp_drv.ver_res  = MY_SCREEN_H;
    disp_drv.flush_cb = disp_flush;
    disp_drv.draw_buf = &disp_draw_buf;
    disp_drv.full_refresh = 0;

    lv_disp_drv_register(&disp_drv);
}
