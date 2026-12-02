/**
  ******************************************************************************
  * @file    lvgl_app.c
  * @brief   仪表盘界面：三块表 + 状态栏 + 信息页
  *
  * 数据流：CAN 收帧 -> g_vehicle -> ui_timer(100ms) -> 刷新控件
  * 按键：KEY0 选择 / KEY1 加 / KEY2 减 / WK_UP 切模式
  *
  * 屏：3.2 寸 ILI9341 320x240，FSMC 16 位并口，驱动见 bsp_lcd.c
  */
#include "lvgl_app.h"

#include "lvgl.h"
#include "lv_port_disp.h"
#include "lv_port_indev.h"
#include "bsp_lcd.h"
#include "bsp_touch.h"
#include "bsp_key.h"
#include "ui_text.h"
#include "lv_font_zh16.h"
#include "bsp_beep.h"
#include "cloud_task.h"
#include "bsp_esp8266.h"

/* 蜂鸣器引脚扫描开关：1 = 上电扫一遍找出蜂鸣器接在哪个脚，0 = 正常启动 */
#define BEEP_SCAN_MODE   0

#if BEEP_SCAN_MODE
static void ui_beep_scan(void);
#endif
#include "spi.h"
#include "can.h"
#include "ota.h"
#include "res_store.h"
#include "iwdg.h"

#include "FreeRTOS.h"
#include "task.h"

/*==============================================================================
 * 1. 控件句柄与全局状态
 *============================================================================*/
static lv_obj_t *m_meters[3];                 /* 0=车速 1=转速 2=水温 */
static lv_meter_indicator_t *ind_speed, *ind_rpm, *ind_temp;
static lv_obj_t *lbl_speed, *lbl_rpm, *lbl_temp, *lbl_status, *lbl_hint, *lbl_board;
static lv_obj_t *key_chip[4];
static lv_obj_t *key_chip_lbl[4];
static uint8_t   key_down_last[4] = {0, 0, 0, 0};
static lv_obj_t *touch_dot;
static lv_obj_t *btn_mode;
static lv_obj_t *lbl_btn_mode;
static lv_obj_t *lamp[3];          /* 报警指示灯：车速 / 转速 / 水温 各一个 */
static lv_obj_t *lbl_title[3];
static lv_obj_t *alarm_border;     /* 报警红框（闪烁） */
static uint8_t   s_alarm[3] = {0, 0, 0};
static uint8_t   s_alarm_any = 0;
static uint32_t  s_alarm_hold[3] = {0, 0, 0};   /* 报警保持时间：进入报警后至少保持 1.5 s 才允许恢复 */

/* 报警次数统计：J-Link 里看这三个变量就知道触发过几次 */
volatile uint32_t g_alarm_spd_cnt = 0;
volatile uint32_t g_alarm_rpm_cnt = 0;
volatile uint32_t g_alarm_tmp_cnt = 0;

/* 报警阈值：超过 ON 触发，低于 OFF 才恢复（留回差防抖） */
#define ALM_SPD_ON   160U
#define ALM_SPD_OFF  150U
#define ALM_RPM_ON   6500U
#define ALM_RPM_OFF  6200U
#define ALM_TMP_ON   105
#define ALM_TMP_OFF  100
#define ALM_HOLD_MS  1500U   /* 触发后至少保持 1.5 s 再判断恢复 */
static lv_obj_t *scr_dash;
static lv_obj_t *scr_info;
static lv_obj_t *dash_dot[2];
static lv_obj_t *lbl_info_lcd, *lbl_info_touch, *lbl_info_can, *lbl_info_cloud;
static lv_obj_t *lbl_info_time, *lbl_info_heap, *lbl_info_mode;
static lv_obj_t *lbl_info_ota;
static uint8_t  s_page    = 0;      /* 0 = 仪表页，1 = 信息页 */
static uint32_t s_page_ms = 0;

static uint8_t s_sel    = 0;   /* 当前选中的表：0=车速 1=转速 2=水温 */
static uint8_t s_manual = 1;   /* 1 = 手动（按键可调） 0 = 仿真/跟随 CAN */

#define COLOR_ACCENT_BLUE   0x00C8FFU
#define COLOR_ACCENT_YELLOW 0xFFC800U
#define COLOR_ACCENT_RED    0xFF5030U

/*==============================================================================
 * 2. 控件创建
 *============================================================================*/
static lv_obj_t * meter_create(int x, int y, int32_t min, int32_t max,
                               lv_color_t color, lv_meter_indicator_t **ind)
{
    lv_obj_t *m = lv_meter_create(lv_scr_act());
    lv_meter_scale_t *s;

    lv_obj_set_size(m, 96, 96);
    lv_obj_set_pos(m, x, y);
    lv_obj_set_style_bg_color(m, lv_color_hex(0x101418), 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 0, 0);

    s = lv_meter_add_scale(m);
    lv_meter_set_scale_ticks(m, s, 21, 1, 8, lv_color_hex(0x808080));
    lv_meter_set_scale_major_ticks(m, s, 5, 2, 10, lv_color_white(), 6);
    lv_meter_set_scale_range(m, s, min, max, 270, 135);

    *ind = lv_meter_add_needle_line(m, s, 2, color, -8);
    return m;
}

static lv_obj_t * label_create(int x, int y, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(lv_scr_act());
    lv_obj_set_pos(l, x, y);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, "--");
    return l;
}

/* 高亮当前选中的那块表（加一圈边框） */
static void ui_highlight(void)
{
    static const uint32_t acc[3] = { COLOR_ACCENT_BLUE, COLOR_ACCENT_YELLOW, COLOR_ACCENT_RED };
    uint8_t i;

    for (i = 0; i < 3U; i++)
    {
        lv_obj_set_style_border_width(m_meters[i], (i == s_sel) ? 2 : 0, 0);
        lv_obj_set_style_border_color(m_meters[i], lv_color_hex(acc[i]), 0);
        lv_obj_set_style_border_opa(m_meters[i], LV_OPA_COVER, 0);
    }
}

static void key_chip_create(uint8_t idx, int x, const char *txt)
{
    lv_obj_t *o = lv_obj_create(lv_scr_act());
    lv_obj_t *l;

    lv_obj_set_size(o, 40, 18);
    lv_obj_set_pos(o, x, 212);
    lv_obj_set_style_radius(o, 6, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x1A2333), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);

    l = lv_label_create(o);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(0x808080), 0);
    lv_obj_center(l);

    key_chip[idx]     = o;
    key_chip_lbl[idx] = l;
}

/* 刷新模式按钮的文字与配色（手动=黄，仿真=绿） */
static void ui_mode_refresh(void)
{
    if (lbl_btn_mode == NULL) return;

    lv_label_set_text(lbl_btn_mode, s_manual ? ZH_MANUAL : ZH_SIM);
    lv_obj_set_style_bg_color(btn_mode, lv_color_hex(s_manual ? 0x2A2010U : 0x102A18U), 0);
    lv_obj_set_style_border_color(btn_mode, lv_color_hex(s_manual ? 0xE0A020U : 0x30C060U), 0);
    lv_obj_set_style_text_color(lbl_btn_mode, lv_color_hex(s_manual ? 0xFFC800U : 0x30E080U), 0);
}

static void ui_set_mode(uint8_t manual)
{
    s_manual = manual ? 1U : 0U;
    CAN_SetAppRx((uint8_t)(s_manual ? 0U : 1U));  /* 手动模式：不再用 CAN 数据覆盖界面数值 */
    ui_mode_refresh();
}

static void ui_create(void)
{
    uint8_t i;

    lv_obj_set_style_bg_color(lv_scr_act(), lv_color_hex(0x000000), 0);

    m_meters[0] = meter_create(8,   6, 0, 240,  lv_color_hex(COLOR_ACCENT_BLUE),   &ind_speed);
    m_meters[1] = meter_create(112, 6, 0, 8000, lv_color_hex(COLOR_ACCENT_YELLOW), &ind_rpm);
    m_meters[2] = meter_create(216, 6, 0, 120,  lv_color_hex(COLOR_ACCENT_RED),    &ind_temp);

    lbl_speed = label_create(20,  106, &lv_font_montserrat_16, lv_color_hex(COLOR_ACCENT_BLUE));
    lbl_rpm   = label_create(124, 106, &lv_font_montserrat_16, lv_color_hex(COLOR_ACCENT_YELLOW));
    lbl_temp  = label_create(228, 106, &lv_font_montserrat_16, lv_color_hex(COLOR_ACCENT_RED));

    lbl_title[0] = label_create(10,  146, &lv_font_zh16, lv_color_hex(0x808080));
    lv_label_set_text(lbl_title[0], ZH_SPEED);
    lbl_title[1] = label_create(114, 146, &lv_font_zh16, lv_color_hex(0x808080));
    lv_label_set_text(lbl_title[1], ZH_RPM);
    lbl_title[2] = label_create(218, 146, &lv_font_zh16, lv_color_hex(0x808080));
    lv_label_set_text(lbl_title[2], ZH_TEMP);

    /* 每块表下方的报警指示灯（默认暗色，报警变红） */
    for (i = 0; i < 3U; i++)
    {
        lamp[i] = lv_obj_create(lv_scr_act());
        lv_obj_set_size(lamp[i], 9, 9);
        lv_obj_set_pos(lamp[i], 10 + (int32_t)i * 104 + 38, 150);
        lv_obj_set_style_radius(lamp[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(lamp[i], lv_color_hex(0x2A3444), 0);
        lv_obj_set_style_bg_opa(lamp[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(lamp[i], 0, 0);
        lv_obj_set_style_pad_all(lamp[i], 0, 0);
        lv_obj_clear_flag(lamp[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    lbl_status = label_create(10, 168, &lv_font_zh16, lv_color_white());
    lv_label_set_text(lbl_status, ZH_MANUAL "  " ZH_SPEED);

    lbl_hint = label_create(10, 190, &lv_font_zh16, lv_color_hex(0x606060));
    lv_label_set_text(lbl_hint, "K0" ZH_SEL "  K1" ZH_PLUS "  K2" ZH_MINUS);

    /* 模式切换按钮：点它或按 WK_UP 都能切 */
    btn_mode = lv_obj_create(lv_scr_act());
    lv_obj_set_size(btn_mode, 64, 22);
    lv_obj_set_pos(btn_mode, 246, 186);
    lv_obj_set_style_radius(btn_mode, 9, 0);
    lv_obj_set_style_bg_color(btn_mode, lv_color_hex(0x2A2010), 0);
    lv_obj_set_style_bg_opa(btn_mode, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn_mode, 1, 0);
    lv_obj_set_style_border_color(btn_mode, lv_color_hex(0xE0A020), 0);
    lv_obj_set_style_pad_all(btn_mode, 0, 0);
    lv_obj_clear_flag(btn_mode, LV_OBJ_FLAG_SCROLLABLE);

    lbl_btn_mode = lv_label_create(btn_mode);
    lv_obj_set_style_text_font(lbl_btn_mode, &lv_font_zh16, 0);
    lv_obj_center(lbl_btn_mode);
    ui_mode_refresh();

    key_chip_create(0, 10,  "K0");
    key_chip_create(1, 56,  "K1");
    key_chip_create(2, 102, "K2");
    key_chip_create(3, 148, "WK");

    /* 触摸指示点：跟着手指走，平时隐藏 */
    touch_dot = lv_obj_create(lv_scr_act());
    lv_obj_set_size(touch_dot, 12, 12);
    lv_obj_set_style_radius(touch_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(touch_dot, lv_color_hex(0xFF3030), 0);
    lv_obj_set_style_bg_opa(touch_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(touch_dot, 2, 0);
    lv_obj_set_style_border_color(touch_dot, lv_color_white(), 0);
    lv_obj_set_style_pad_all(touch_dot, 0, 0);
    lv_obj_clear_flag(touch_dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(touch_dot, LV_OBJ_FLAG_HIDDEN);

    /* 页面指示小圆点：仪表页 / 信息页 */
    for (i = 0; i < 2U; i++)
    {
        dash_dot[i] = lv_obj_create(lv_scr_act());
        lv_obj_set_size(dash_dot[i], 6, 6);
        lv_obj_set_pos(dash_dot[i], 298 + (int32_t)i * 10, 224);
        lv_obj_set_style_radius(dash_dot[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dash_dot[i], lv_color_hex(i == 0U ? 0xFFFFFF : 0x505860), 0);
        lv_obj_set_style_bg_opa(dash_dot[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(dash_dot[i], 0, 0);
        lv_obj_set_style_pad_all(dash_dot[i], 0, 0);
        lv_obj_clear_flag(dash_dot[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    lbl_board = label_create(196, 212, &lv_font_montserrat_14, lv_color_hex(0x505050));
    lv_label_set_text_fmt(lbl_board, "LCD %04lX %s",
                          (unsigned long)(BSP_LCD_ReadID() & 0xFFFFU),
                          (BSP_LCD_GetRsOffset() == 0x7EU) ? "A6" : "A10");

    /* 报警红框：整屏描边，1 Hz 闪烁 */
    alarm_border = lv_obj_create(lv_scr_act());
    lv_obj_set_size(alarm_border, 320, 240);
    lv_obj_set_pos(alarm_border, 0, 0);
    lv_obj_set_style_bg_opa(alarm_border, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(alarm_border, 3, 0);
    lv_obj_set_style_border_color(alarm_border, lv_color_hex(0xFF2020), 0);
    lv_obj_set_style_radius(alarm_border, 0, 0);
    lv_obj_clear_flag(alarm_border, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(alarm_border, LV_OBJ_FLAG_HIDDEN);

    ui_highlight();
}

/*==============================================================================
 * 2.1 信息页
 *============================================================================*/
static lv_obj_t *info_line(int x, int y, const char *txt)
{
    lv_obj_t *l = lv_label_create(scr_info);

    lv_obj_set_pos(l, x, y);
    lv_obj_set_style_text_font(l, &lv_font_zh16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(0xC0C8D8), 0);
    lv_label_set_text(l, txt);
    return l;
}

static void ui_create_info(void)
{
    lv_obj_t *title;
    lv_obj_t *hint;

    scr_info = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_info, lv_color_hex(0x05070C), 0);
    lv_obj_set_style_bg_opa(scr_info, LV_OPA_COVER, 0);

    title = lv_label_create(scr_info);
    lv_obj_set_pos(title, 12, 10);
    lv_obj_set_style_text_font(title, &lv_font_zh16, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_label_set_text(title, ZH_INFO_TITLE);

    lbl_info_lcd   = info_line(12, 44,  "LCD      ----");
    lbl_info_touch = info_line(12, 70,  ZH_TOUCH "  ----");
    lbl_info_can   = info_line(12, 96,  "CAN      ----");
    lbl_info_time  = info_line(12, 122, ZH_UPTIME " ----");
    lbl_info_heap  = info_line(12, 148, ZH_HEAP " ----");
    lbl_info_mode  = info_line(12, 174, ZH_MODE "   ----");
    lbl_info_cloud = info_line(12, 196, ZH_CLOUD " " ZH_CLOUD_OFF);
    lbl_info_ota   = info_line(12, 220, "OTA      ----");

    hint = lv_label_create(scr_info);
    lv_obj_set_pos(hint, 12, 248);
    lv_obj_set_style_text_font(hint, &lv_font_zh16, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x606060), 0);
    lv_label_set_text(hint, ZH_BACK);
}

static void ui_page_dots(void)
{
    uint8_t i;

    for (i = 0; i < 2U; i++)
    {
        if (dash_dot[i])
        {
            lv_obj_set_style_bg_color(dash_dot[i],
                lv_color_hex((i == s_page) ? 0xFFFFFF : 0x505860), 0);
        }
    }
}

static void ui_show_page(uint8_t page)
{
    if (page == s_page) return;
    if ((HAL_GetTick() - s_page_ms) < 380U) return;   /* 页面切换防抖：380 ms 内不重复切换 */

    s_page    = page;
    s_page_ms = HAL_GetTick();

    if (page == 0U)
        lv_scr_load_anim(scr_dash, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 260, 0, false);
    else
        lv_scr_load_anim(scr_info, LV_SCR_LOAD_ANIM_MOVE_LEFT, 260, 0, false);

    ui_page_dots();
}

/*==============================================================================
 * 3. 工具函数
 *============================================================================*/
static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* 三表联动：手动调一个值，另外两个按下面的公式跟着变
 *   rpm  = 800 + speed * 30      (0~240 km/h  ->  800~8000 rpm)
 *   temp = 80  + speed / 16      (0~240 km/h  ->  80~95  )
 * 这样演示时三块表不会互相矛盾 */
static void ui_couple(uint8_t src)
{
    int32_t spd;

    if (src == 0U)                       /* 改车速 -> 反算转速和水温 */
    {
        spd = (int32_t)g_vehicle.speed;
        g_vehicle.rpm  = (uint16_t)clamp_i32(800 + spd * 30, 0, 8000);
        g_vehicle.temp = (int16_t)clamp_i32(80 + spd / 16, 0, 120);
    }
    else if (src == 1U)                  /* 改转速 -> 反算车速和水温 */
    {
        spd = clamp_i32(((int32_t)g_vehicle.rpm - 800) / 30, 0, 240);
        g_vehicle.speed = (uint16_t)spd;
        g_vehicle.temp  = (int16_t)clamp_i32(80 + spd / 16, 0, 120);
    }
    else                                 /* 改水温 -> 反算车速和转速 */
    {
        spd = clamp_i32(((int32_t)g_vehicle.temp - 80) * 16, 0, 240);
        g_vehicle.speed = (uint16_t)spd;
        g_vehicle.rpm   = (uint16_t)clamp_i32(800 + spd * 30, 0, 8000);
    }
}

static void ui_adjust(int32_t dir)
{
    switch (s_sel)
    {
    case 0:
        g_vehicle.speed = (uint16_t)clamp_i32((int32_t)g_vehicle.speed + dir * 5, 0, 240);
        break;
    case 1:
        g_vehicle.rpm = (uint16_t)clamp_i32((int32_t)g_vehicle.rpm + dir * 200, 0, 8000);
        break;
    default:
        g_vehicle.temp = (int16_t)clamp_i32((int32_t)g_vehicle.temp + dir * 2, 0, 120);
        break;
    }

    ui_couple(s_sel);  /* 联动另外两块表 */
    ui_set_mode(1U);   /* 手动调过就切到手动模式，避免被 CAN 数据覆盖 */
}

static const char *ui_sel_name(void)
{
    static const char *n[3] = { ZH_SPEED, ZH_RPM, ZH_TEMP };
    return n[s_sel % 3U];
}

static void ui_key_poll(void)
{
    static uint8_t s_can_last = 0U;
    uint8_t keys  = g_vehicle.keys;
    uint8_t press = (uint8_t)(keys & (uint8_t)(~s_can_last));
    uint8_t ev    = BSP_Key_Scan();

    s_can_last = keys;

    if (ev != 0U)
    {
        switch (ev)
        {
        case BSP_KEY_EV_K0:
            s_sel = (uint8_t)((s_sel + 1U) % 3U);
            ui_highlight();
            break;
        case BSP_KEY_EV_K1:
            ui_adjust(+1);
            break;
        case BSP_KEY_EV_K2:
            ui_adjust(-1);
            break;
        case BSP_KEY_EV_WK:
            ui_set_mode(s_manual ? 0U : 1U);
            break;
        default:
            break;
        }
    }

    /* 0x201 d[0] 来自 F103-B 的按键位图：bit0=PB0 bit1=PB1 bit2=PB5 bit3=PB6 */
    if ((press & 0x01U) != 0U)
    {
        s_sel = (uint8_t)((s_sel + 1U) % 3U);
        ui_highlight();
    }
    if ((press & 0x02U) != 0U) { ui_adjust(+1); }
    if ((press & 0x04U) != 0U) { ui_adjust(-1); }
    if ((press & 0x08U) != 0U) { ui_set_mode(s_manual ? 0U : 1U); }
}
/*==============================================================================
 * 4. 触摸：20 ms 采一次
 *============================================================================*/
/* 手势识别：按下到抬起 600 ms 内、位移小于 14px 算单击 */
static uint8_t  s_tap_down = 0;
static uint32_t s_tap_ms   = 0;
static uint16_t s_tap_x0 = 0, s_tap_y0 = 0;   /* 按下点 */
static uint16_t s_tap_xl = 0, s_tap_yl = 0;   /* 抬起点 */
static int32_t  s_swipe_dx = 0, s_swipe_dy = 0; /* 滑动最大位移（用来判方向） */

static void ui_touch_cb(lv_timer_t *t)
{
    uint16_t tx, ty;
    uint8_t  pressed = BSP_Touch_IsPressed(&tx, &ty);

    (void)t;

    if (pressed)
    {
        s_tap_xl = tx;
        s_tap_yl = ty;

        lv_obj_set_pos(touch_dot, (lv_coord_t)tx - 6, (lv_coord_t)ty - 6);
        lv_obj_clear_flag(touch_dot, LV_OBJ_FLAG_HIDDEN);

        if (!s_tap_down)
        {
            s_tap_down = 1U;
            s_tap_ms   = HAL_GetTick();
            s_tap_x0   = tx;
            s_tap_y0   = ty;
            s_swipe_dx = 0;
            s_swipe_dy = 0;
        }
        else
        {
            int32_t cdx = (int32_t)tx - (int32_t)s_tap_x0;
            int32_t cdy = (int32_t)ty - (int32_t)s_tap_y0;

            if (((cdx < 0) ? -cdx : cdx) > ((s_swipe_dx < 0) ? -s_swipe_dx : s_swipe_dx)) s_swipe_dx = cdx;
            if (((cdy < 0) ? -cdy : cdy) > ((s_swipe_dy < 0) ? -s_swipe_dy : s_swipe_dy)) s_swipe_dy = cdy;
        }
    }
    else
    {
        lv_obj_add_flag(touch_dot, LV_OBJ_FLAG_HIDDEN);

        if (s_tap_down)
        {
            uint32_t dt = HAL_GetTick() - s_tap_ms;
            int32_t  dx = (int32_t)s_tap_xl - (int32_t)s_tap_x0;
            int32_t  dy = (int32_t)s_tap_yl - (int32_t)s_tap_y0;

            int32_t adx = (s_swipe_dx < 0) ? -s_swipe_dx : s_swipe_dx;
            int32_t ady = (s_swipe_dy < 0) ? -s_swipe_dy : s_swipe_dy;

            s_tap_down = 0U;

            /* 横向滑动 >50px 且水平位移大于垂直的 1.5 倍 -> 翻页 */
            if ((dt < 1200U) && (adx > 50) && (adx > (ady * 3) / 2))
            {
                if (s_swipe_dx < 0) ui_show_page(1U);   /* 左滑 -> 信息页 */
                else                ui_show_page(0U);   /* 右滑 -> 仪表页 */
                return;
            }

            /* 单击：在仪表页上判断点到了哪块区域 */
            if ((s_page == 0U) && (dt < 600U) && (dx > -14) && (dx < 14) && (dy > -14) && (dy < 14))
            {
                uint8_t i;

                /* 右上角模式按钮区 */
                if (((int32_t)s_tap_xl >= 240) && ((int32_t)s_tap_xl <= 316) &&
                    ((int32_t)s_tap_yl >= 180) && ((int32_t)s_tap_yl <= 214))
                {
                    ui_set_mode(s_manual ? 0U : 1U);
                    return;
                }

                for (i = 0; i < 3U; i++)
                {
                    int32_t mx = 8 + (int32_t)i * 104;      /* 三块表的横向区域 */
                    int32_t cy = (int32_t)s_tap_yl;

                    if (((int32_t)s_tap_xl >= mx - 6) && ((int32_t)s_tap_xl <= mx + 102) &&
                        (cy >= 0) && (cy <= 108))
                    {
                        s_sel = i;
                        ui_highlight();
                        break;
                    }
                }
            }
        }
    }
}

/*==============================================================================
 * 5. 报警：100 ms 检查一次
 *============================================================================*/
static void ui_alarm_update(uint32_t now)
{
    uint8_t any;
    uint8_t i;

    /* 车速 >= 160 触发，< 150 才恢复（回差 10） */
    if (g_vehicle.speed >= ALM_SPD_ON)
    {
        if (!s_alarm[0]) { s_alarm[0] = 1U; g_alarm_spd_cnt++; }
        s_alarm_hold[0] = now + ALM_HOLD_MS;
    }
    else if (s_alarm[0] && (g_vehicle.speed < ALM_SPD_OFF) &&
             ((int32_t)(now - s_alarm_hold[0]) >= 0))
    {
        s_alarm[0] = 0U;
    }

    /* 转速 >= 6500 触发 */
    if (g_vehicle.rpm >= ALM_RPM_ON)
    {
        if (!s_alarm[1]) { s_alarm[1] = 1U; g_alarm_rpm_cnt++; }
        s_alarm_hold[1] = now + ALM_HOLD_MS;
    }
    else if (s_alarm[1] && (g_vehicle.rpm < ALM_RPM_OFF) &&
             ((int32_t)(now - s_alarm_hold[1]) >= 0))
    {
        s_alarm[1] = 0U;
    }

    /* 水温 >= 105 触发 */
    if (g_vehicle.temp >= ALM_TMP_ON)
    {
        if (!s_alarm[2]) { s_alarm[2] = 1U; g_alarm_tmp_cnt++; }
        s_alarm_hold[2] = now + ALM_HOLD_MS;
    }
    else if (s_alarm[2] && (g_vehicle.temp < ALM_TMP_OFF) &&
             ((int32_t)(now - s_alarm_hold[2]) >= 0))
    {
        s_alarm[2] = 0U;
    }

    any = (uint8_t)(s_alarm[0] | s_alarm[1] | s_alarm[2]);

    if (any != s_alarm_any)
    {
        s_alarm_any = any;

        for (i = 0; i < 3U; i++)
        {
            lv_obj_set_style_bg_color(lamp[i],
                lv_color_hex(s_alarm[i] ? 0xFF2020U : 0x2A3444U), 0);
            lv_obj_set_style_text_color(lbl_title[i],
                lv_color_hex(s_alarm[i] ? 0xFF4040U : 0x808080U), 0);
        }

        BSP_Beep_Pattern(s_alarm_any);

        if (s_alarm_any)
        {
            lv_obj_clear_flag(alarm_border, LV_OBJ_FLAG_HIDDEN);
            return;                     /* 有报警就先亮着，交给下面的闪烁逻辑 */
        }

        lv_obj_add_flag(alarm_border, LV_OBJ_FLAG_HIDDEN);
    }

    if (s_alarm_any)
    {
        if ((now / 500U) & 1U) lv_obj_clear_flag(alarm_border, LV_OBJ_FLAG_HIDDEN);
        else                   lv_obj_add_flag(alarm_border, LV_OBJ_FLAG_HIDDEN);
    }
}

static const char *cloud_state_zh(void)
{
    switch (g_cloud.state)
    {
    case CLOUD_CONNECTING: return ZH_CLOUD_CONN;
    case CLOUD_ONLINE:     return ZH_CLOUD_ONLN;
    case CLOUD_ERROR:      return ZH_CLOUD_ERR;
    default:               return ZH_CLOUD_OFF;
    }
}

static void ui_timer_cb(lv_timer_t *t)
{
    static uint16_t sim = 0;
    uint32_t now = HAL_GetTick();
    uint8_t  i;

    (void)t;

    ui_alarm_update(now);        /* 报警判断：红灯 / 红框 */

#if CAN_DEBUG_SERIAL
    CAN_DebugTick();             /* 串口打印 CAN 状态 + 心跳帧 */
#endif

    if (s_manual)
    {
        lv_label_set_text_fmt(lbl_status, ZH_MANUAL "  %s", ui_sel_name());
    }
    else if ((now - g_vehicle.last_tick) > 300U)
    {
        sim = (uint16_t)((sim + 1) % 241U);
        g_vehicle.speed = sim;
        g_vehicle.rpm   = (uint16_t)(800U + sim * 30U);
        g_vehicle.temp  = (int16_t)(80 + (sim % 15));
        lv_label_set_text(lbl_status, ZH_SIM "  " ZH_NO_CAN);
    }
    else
    {
        lv_label_set_text_fmt(lbl_status, "CAN 0x200:%lu  0x201:%lu",
                              (unsigned long)g_vehicle.rx_200,
                              (unsigned long)g_vehicle.rx_201);
    }

    /* 报警时状态栏显示具体是哪一项 */
    if (s_alarm_any)
    {
        if (s_alarm[2])      lv_label_set_text(lbl_status, ZH_ALARM "  " ZH_TEMP);
        else if (s_alarm[0]) lv_label_set_text(lbl_status, ZH_ALARM "  " ZH_SPEED);
        else                 lv_label_set_text(lbl_status, ZH_ALARM "  " ZH_RPM);

        lv_obj_set_style_text_color(lbl_status, lv_color_hex(0xFF4040), 0);
    }
    else
    {
        lv_obj_set_style_text_color(lbl_status, lv_color_white(), 0);
    }

    lv_meter_set_indicator_value(m_meters[0], ind_speed, g_vehicle.speed);
    lv_meter_set_indicator_value(m_meters[1], ind_rpm,   g_vehicle.rpm);
    lv_meter_set_indicator_value(m_meters[2], ind_temp,  g_vehicle.temp);

    lv_label_set_text_fmt(lbl_speed, "%d", g_vehicle.speed);
    lv_label_set_text_fmt(lbl_rpm,   "%d", g_vehicle.rpm);
    lv_label_set_text_fmt(lbl_temp,  "%d", g_vehicle.temp);

    /* 按键指示灯：按下变亮（100 ms 刷一次足够） */
    for (i = 0; i < 4U; i++)
    {
        uint8_t down = BSP_Key_IsDown((bsp_key_id_t)i);

        if (down != key_down_last[i])
        {
            key_down_last[i] = down;
            lv_obj_set_style_bg_color(key_chip[i],
                lv_color_hex(down ? 0x00C8FFU : 0x1A2333U), 0);
            lv_obj_set_style_text_color(key_chip_lbl[i],
                lv_color_hex(down ? 0x0B1220U : 0x808080U), 0);
        }
    }

    /* 信息页刷新 */
    if (s_page == 1U)
    {
        uint16_t rx = 0, ry = 0;

        BSP_Touch_ReadRaw(&rx, &ry);

        lv_label_set_text_fmt(lbl_info_lcd, "LCD     %04lX  RS %s",
                              (unsigned long)(BSP_LCD_ReadID() & 0xFFFFU),
                              (BSP_LCD_GetRsOffset() == 0x7EU) ? "A6" : "A10");
        lv_label_set_text_fmt(lbl_info_touch, ZH_TOUCH "  %u, %u",
                              (unsigned)rx, (unsigned)ry);
        lv_label_set_text_fmt(lbl_info_can, "CAN     rx200 %lu  rx201 %lu  err %lu",
                              (unsigned long)g_vehicle.rx_200,
                              (unsigned long)g_vehicle.rx_201,
                              (unsigned long)g_vehicle.err_cnt);
        lv_label_set_text_fmt(lbl_info_time, ZH_UPTIME "  %lu s",
                              (unsigned long)(now / 1000U));
        lv_label_set_text_fmt(lbl_info_heap, ZH_HEAP "  %u B",
                              (unsigned)xPortGetFreeHeapSize());
        {
            const ota_meta_t *om = OTA_GetMeta();
            const char *ost = "NONE";

            if (om->magic == OTA_MAGIC)
            {
                if (om->state == OTA_STATE_PENDING)        ost = "WAIT";
                else if (om->state == OTA_STATE_INSTALLED) ost = "RUN";
                else if (om->state == OTA_STATE_RECEIVING) ost = "RECV";
                else if (om->state == OTA_STATE_FAILED)    ost = "FAIL";
            }
            lv_label_set_text_fmt(lbl_info_ota, "OTA v%u %s pf%lu  RES v%u s%lu",
                                  (unsigned)om->version, ost,
                                  (unsigned long)om->fail_cnt,
                                  (unsigned)Res_Version(),
                                  (unsigned long)Res_Seq());
        }
        lv_label_set_text(lbl_info_mode, s_manual ? (ZH_MODE "   " ZH_MANUAL)
                                                  : (ZH_MODE "   " ZH_SIM));
        {
            const char *tail = g_cloud.err;

            /* AT 出错时把诊断分类（NO DATA / BOOTLOG / GARBAGE / ECHO / TEXT）附在状态后面 */
            if (((g_cloud.err[0] == 'A') && (g_cloud.err[1] == 'T') && (g_cloud.err[2] == ' ')) ||
                ((g_cloud.err[0] == 'W') && (g_cloud.err[1] == 'I') && (g_cloud.err[2] == 'F')) ||
                ((g_cloud.err[0] == 'T') && (g_cloud.err[1] == 'C') && (g_cloud.err[2] == 'P')))
            {
                tail = g_esp_diag;
            }

            lv_label_set_text_fmt(lbl_info_cloud, ZH_CLOUD " %s rx%lu %s",
                                  cloud_state_zh(),
                                  (unsigned long)g_esp_rx_bytes,
                                  tail);
        }
    }

    IWDG_Feed();          /* 喂狗：UI 任务活着就说明界面还在跑 */
}

/*==============================================================================
 * 6. 初始化
 *============================================================================*/
void lvgl_app_init(void)
{
    /* 仿真初值，避免上电瞬间三块表都是 0 */
    g_vehicle.speed = 60;
    g_vehicle.rpm   = 2400;
    g_vehicle.temp  = 85;

    /* 先扫 CAN 引脚：PD0/PD1 与 LCD 的 FSMC 复用，必须在 LCD 初始化之前做 */
    (void)CAN_PinScan();

    BSP_LCD_Init();          /* FSMC + ILI9341 + 触摸 */
    BSP_Touch_Init();
    BSP_Key_Init();
    BSP_Beep_Init();

    SPI1_Init();
    CAN_AppInit();
    Cloud_Start();          /* WiFi + MQTT 联网任务（内部自己连热点、连 broker） */

    lv_init();
    lv_port_disp_init();
    lv_port_indev_init();

    scr_dash = lv_scr_act();
    ui_create();
    ui_create_info();

#if BEEP_SCAN_MODE
    ui_beep_scan();
#endif

    lv_timer_create(ui_timer_cb, 100, NULL);
    lv_timer_create(ui_touch_cb, 20, NULL);
}

uint8_t APP_IsManual(void)
{
    return s_manual;
}

void lvgl_app_handler(void)
{
    lv_timer_handler();
}


/*==============================================================================
 * 7. 蜂鸣器引脚扫描（BEEP_SCAN_MODE 为 0 时不编译）
 *============================================================================*/
#if BEEP_SCAN_MODE
typedef struct { const char *name; GPIO_TypeDef *port; uint16_t pin; } beep_cand_t;

static const beep_cand_t s_beep_cands[] =
{
    { "PB8",  GPIOB, GPIO_PIN_8  },
    { "PB9",  GPIOB, GPIO_PIN_9  },
    { "PB10", GPIOB, GPIO_PIN_10 },
    { "PB11", GPIOB, GPIO_PIN_11 },
    { "PB12", GPIOB, GPIO_PIN_12 },
    { "PB13", GPIOB, GPIO_PIN_13 },
    { "PB14", GPIOB, GPIO_PIN_14 },
    { "PC0",  GPIOC, GPIO_PIN_0  },
    { "PC1",  GPIOC, GPIO_PIN_1  },
    { "PC2",  GPIOC, GPIO_PIN_2  },
    { "PC3",  GPIOC, GPIO_PIN_3  },
    { "PC4",  GPIOC, GPIO_PIN_4  },
    { "PC5",  GPIOC, GPIO_PIN_5  },
    { "PC8",  GPIOC, GPIO_PIN_8  },
    { "PC9",  GPIOC, GPIO_PIN_9  },
    { "PC10", GPIOC, GPIO_PIN_10 },
    { "PC11", GPIOC, GPIO_PIN_11 },
    { "PC12", GPIOC, GPIO_PIN_12 },
    { "PA1",  GPIOA, GPIO_PIN_1  },
    { "PA2",  GPIOA, GPIO_PIN_2  },
    { "PA3",  GPIOA, GPIO_PIN_3  },
    { "PA8",  GPIOA, GPIO_PIN_8  },
    { "PA15", GPIOA, GPIO_PIN_15 },
    { "PE5",  GPIOE, GPIO_PIN_5  },
    { "PE6",  GPIOE, GPIO_PIN_6  },
    { "PF8",  GPIOF, GPIO_PIN_8  },
    { "PF9",  GPIOF, GPIO_PIN_9  },
    { "PF10", GPIOF, GPIO_PIN_10 },
    { "PF13", GPIOF, GPIO_PIN_13 },
    { "PF14", GPIOF, GPIO_PIN_14 },
    { "PF15", GPIOF, GPIO_PIN_15 },
    { "PG8",  GPIOG, GPIO_PIN_8  },
    { "PG9",  GPIOG, GPIO_PIN_9  },
};

static void ui_beep_scan(void)
{
    lv_obj_t *ov = lv_obj_create(lv_scr_act());
    lv_obj_t *l1, *l2, *l3, *l4;
    uint32_t i;
    const uint32_t n = (uint32_t)(sizeof(s_beep_cands) / sizeof(s_beep_cands[0]));

    lv_obj_set_size(ov, 320, 240);
    lv_obj_set_pos(ov, 0, 0);
    lv_obj_set_style_bg_color(ov, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ov, 0, 0);
    lv_obj_set_style_radius(ov, 0, 0);
    lv_obj_clear_flag(ov, LV_OBJ_FLAG_SCROLLABLE);

    l1 = lv_label_create(ov);
    lv_obj_set_pos(l1, 14, 16);
    lv_obj_set_style_text_font(l1, &lv_font_zh16, 0);
    lv_obj_set_style_text_color(l1, lv_color_hex(0x30E080), 0);
    lv_label_set_text(l1, ZH_BEEP_SCAN);

    l2 = lv_label_create(ov);
    lv_obj_set_pos(l2, 14, 60);
    lv_obj_set_style_text_font(l2, &lv_font_zh16, 0);
    lv_obj_set_style_text_color(l2, lv_color_white(), 0);
    lv_label_set_text(l2, "0 / 0");

    l3 = lv_label_create(ov);
    lv_obj_set_pos(l3, 14, 96);
    lv_obj_set_style_text_font(l3, &lv_font_zh16, 0);
    lv_obj_set_style_text_color(l3, lv_color_hex(0xFFC800), 0);
    lv_label_set_text(l3, "--");

    l4 = lv_label_create(ov);
    lv_obj_set_pos(l4, 14, 150);
    lv_obj_set_style_text_font(l4, &lv_font_zh16, 0);
    lv_obj_set_style_text_color(l4, lv_color_hex(0x808080), 0);
    lv_label_set_text(l4, ZH_BEEP_HINT);

    /* 提示：扫描过程中按 KEY0 停止 */
    {
        lv_obj_t *l5 = lv_label_create(ov);
        lv_obj_set_pos(l5, 14, 186);
        lv_obj_set_style_text_font(l5, &lv_font_zh16, 0);
        lv_obj_set_style_text_color(l5, lv_color_hex(0x606060), 0);
        lv_label_set_text(l5, "K0 STOP");
    }

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();

    for (i = 0; i < n; i++)
    {
        GPIO_InitTypeDef g = {0};

        lv_label_set_text_fmt(l2, "%lu / %lu", (unsigned long)(i + 1U), (unsigned long)n);
        lv_label_set_text(l3, s_beep_cands[i].name);
        lv_timer_handler();

        g.Pin   = s_beep_cands[i].pin;
        g.Mode  = GPIO_MODE_OUTPUT_PP;
        g.Pull  = GPIO_NOPULL;
        g.Speed = GPIO_SPEED_FREQ_LOW;
        HAL_GPIO_Init(s_beep_cands[i].port, &g);

        HAL_GPIO_WritePin(s_beep_cands[i].port, s_beep_cands[i].pin, GPIO_PIN_SET);
        HAL_Delay(150U); IWDG_Feed();
        HAL_GPIO_WritePin(s_beep_cands[i].port, s_beep_cands[i].pin, GPIO_PIN_RESET);
        HAL_Delay(150U); IWDG_Feed();
        HAL_GPIO_WritePin(s_beep_cands[i].port, s_beep_cands[i].pin, GPIO_PIN_SET);
        HAL_Delay(150U); IWDG_Feed();
        HAL_GPIO_WritePin(s_beep_cands[i].port, s_beep_cands[i].pin, GPIO_PIN_RESET);
        HAL_Delay(150U); IWDG_Feed();

        g.Mode = GPIO_MODE_INPUT;
        HAL_GPIO_Init(s_beep_cands[i].port, &g);

        /* 每扫一个脚检查一次 KEY0，按下就停 */
        if (BSP_Key_Scan() == BSP_KEY_EV_K0)
        {
            lv_timer_handler();
            return;                 /* 按了 KEY0：就定这个脚，退出扫描 */
        }
    }

    /* 扫描结束，删掉遮罩层 */
    lv_obj_del(ov);
    lv_timer_handler();
}
#endif

/*==============================================================================
 * 8. FreeRTOS 任务
 *============================================================================*/
static void lvgl_task(void *argument)
{
    (void)argument;

    lvgl_app_init();

    for (;;)
    {
        ui_key_poll();           /* 5 ms：按键扫描 + 模式请求 */

        {
            int8_t req = Cloud_TakeModeRequest();
            if (req >= 0) ui_set_mode((uint8_t)req);   /* 云端要求切模式（sim / manual） */
        }
        BSP_Beep_Task();         /* 蜂鸣器节奏 */
        lvgl_app_handler();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void lvgl_app_start(void)
{
    /* 6KB 栈：LVGL 绘制缓冲和回调都在这上面 */
    xTaskCreate(lvgl_task, "LVGL", 1536, NULL, 4, NULL);
}
