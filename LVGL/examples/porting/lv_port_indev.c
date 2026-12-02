/**
 ******************************************************************************
 * @file    lv_port_indev.c
 * @brief   LVGL 8.3 触摸屏移植 —— STM32F407
 *
 * @note    对应指导书第 7 章 7.3 ~ 7.6。
 *          你只需要实现 bsp_touch.c 里的 BSP_Touch_IsPressed()；
 *          方向不对就改 lvgl_app_config.h 里的 TOUCH_ROTATION。
 ******************************************************************************
 */
#include "lv_port_indev.h"
#include "lvgl_app_config.h"
#include "bsp_touch.h"

/*==============================================================================
 * 1. 坐标映射
 *============================================================================*/
/**
 * @brief  把触摸芯片的原始坐标转换成 LVGL 屏幕坐标
 * @note   指导书 7.6 的原句：
 *             (*x) = 320 - tp_dev.tp[0].y;
 *             (*y) = tp_dev.tp[0].x;
 *         那是"旋转 90°"的写法（TOUCH_ROTATION == 1）。
 *         下面把 4 个方向都写全了，改宏即可。
 */
static void touch_map_xy(uint16_t raw_x, uint16_t raw_y, lv_coord_t *x, lv_coord_t *y)
{
    /* 归一化到屏幕像素范围：电容屏是恒等变换，电阻屏是线性映射 */
    int32_t px = (int32_t)raw_x * MY_SCREEN_W / TOUCH_RAW_W;
    int32_t py = (int32_t)raw_y * MY_SCREEN_H / TOUCH_RAW_H;

#if   TOUCH_ROTATION == 0
    *x = (lv_coord_t)px;
    *y = (lv_coord_t)py;
#elif TOUCH_ROTATION == 1
    *x = (lv_coord_t)(MY_SCREEN_W - py);
    *y = (lv_coord_t)px;
#elif TOUCH_ROTATION == 2
    *x = (lv_coord_t)(MY_SCREEN_W - px);
    *y = (lv_coord_t)(MY_SCREEN_H - py);
#else
    *x = (lv_coord_t)py;
    *y = (lv_coord_t)(MY_SCREEN_H - px);
#endif

    /* 越界保护：坐标超出屏幕会让 LVGL 往缓冲区外写，直接 HardFault */
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
    if (*x >= MY_SCREEN_W) *x = MY_SCREEN_W - 1;
    if (*y >= MY_SCREEN_H) *y = MY_SCREEN_H - 1;
}

/*==============================================================================
 * 2. 读取回调 —— LVGL 每 LV_INDEV_DEF_READ_PERIOD（默认 30ms）调用一次
 *============================================================================*/
static void touchpad_read(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    static lv_coord_t last_x = 0;
    static lv_coord_t last_y = 0;

    uint16_t raw_x = 0, raw_y = 0;

    if (BSP_Touch_IsPressed(&raw_x, &raw_y))
    {
        touch_map_xy(raw_x, raw_y, &last_x, &last_y);
        data->state = LV_INDEV_STATE_PRESSED;
    }
    else
    {
        /* 松手时必须保留最后坐标，清 0 会出现"一点就跳到左上角" */
        data->state = LV_INDEV_STATE_RELEASED;
    }

    data->point.x = last_x;
    data->point.y = last_y;

    /* 单点触摸，不需要连续读取 */
    data->continue_reading = false;
}

/*==============================================================================
 * 3. 注册输入设备
 *============================================================================*/
void lv_port_indev_init(void)
{
    static lv_indev_drv_t indev_drv;

    lv_indev_drv_init(&indev_drv);
    indev_drv.type    = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = touchpad_read;

    lv_indev_drv_register(&indev_drv);

    /* 指导书 7.4 让你把 mouse/keypad/encoder/button 的注册注释掉 ——
     * 本文件本来就没有写这四种，所以不需要再注释。 */
}
