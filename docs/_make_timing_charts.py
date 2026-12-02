
# -*- coding: utf-8 -*-
import os, math
from PIL import Image, ImageDraw, ImageFont

OUT = os.path.dirname(os.path.abspath(__file__))
S = 2
BG   = (10, 14, 20)
GRID = (30, 40, 52)
GRID2= (44, 56, 72)
TXT  = (230, 237, 243)
MUT  = (138, 152, 168)
BLUE = (79, 195, 247)
YEL  = (255, 213, 79)
ORG  = (255, 112, 67)
GRN  = (48, 192, 96)
PUR  = (186, 140, 255)
GRY  = (96, 108, 124)
RED  = (255, 82, 82)
DARK = (12, 16, 22)

RG = "C:/Windows/Fonts/msyh.ttc"
BD = "C:/Windows/Fonts/msyhbd.ttc"
_cache = {}
def F(sz, bold=False):
    k = (sz, bold)
    if k not in _cache:
        _cache[k] = ImageFont.truetype(BD if bold else RG, int(sz * S))
    return _cache[k]

class Cv:
    def __init__(self, w, h):
        self.w, self.h = w, h
        self.im = Image.new("RGB", (w * S, h * S), BG)
        self.d = ImageDraw.Draw(self.im)
    def rect(self, x0, y0, x1, y1, fill, r=0, outline=None, width=1):
        box = [x0 * S, y0 * S, x1 * S, y1 * S]
        if r > 0:
            self.d.rounded_rectangle(box, radius=r * S, fill=fill, outline=outline, width=int(width * S))
        else:
            self.d.rectangle(box, fill=fill, outline=outline, width=int(width * S))
    def line(self, x0, y0, x1, y1, fill, width=1):
        self.d.line([x0 * S, y0 * S, x1 * S, y1 * S], fill=fill, width=max(1, int(width * S)))
    def dash(self, x0, y0, x1, y1, fill, width=1, on=6, off=5):
        dx, dy = x1 - x0, y1 - y0
        L = math.hypot(dx, dy)
        if L == 0: return
        ux, uy = dx / L, dy / L
        t = 0.0
        while t < L:
            e = min(t + on, L)
            self.d.line([(x0 + ux * t) * S, (y0 + uy * t) * S, (x0 + ux * e) * S, (y0 + uy * e) * S],
                        fill=fill, width=max(1, int(width * S)))
            t = e + off
    def text(self, x, y, s, sz=14, color=TXT, bold=False, anchor="la"):
        self.d.text((x * S, y * S), s, font=F(sz, bold), fill=color, anchor=anchor)
    def tw(self, s, sz=14, bold=False):
        return self.d.textlength(s, font=F(sz, bold)) / S
    def save(self, name):
        p = os.path.join(OUT, name)
        self.im.resize((self.w, self.h), Image.LANCZOS).save(p, "PNG")
        print("saved", p)

# ---------------------------------------------------------------- 图 1
def fig1():
    c = Cv(1380, 640)
    c.text(40, 30, "图 1  端到端时延分解", 24, TXT, True)
    c.text(40, 66, "同一时间轴（ms），按代码参数累加；网络段为 RTT 估计值", 14, MUT)

    x0, x1, xmax = 290, 1310, 700
    X = lambda ms: x0 + (ms / xmax) * (x1 - x0)

    for ms in range(0, 701, 100):
        c.line(X(ms), 112, X(ms), 505, GRID, 1)
        c.text(X(ms), 516, str(ms), 12, MUT, anchor="ma")

    rows = [
        ("按键 → 屏幕", "采样 5 + 消抖 15", [("", 0, 5, ORG), ("", 5, 20, ORG), ("渲染 ≤100", 20, 120, BLUE)]),
        ("CAN → 屏幕",  "中断 µs 级",        [("", 0, 0.6, ORG), ("渲染 ≤100", 0.6, 100.6, BLUE)]),
        ("按键 → 网页", "采样+消抖 20",      [("", 0, 20, ORG), ("渲染 100", 20, 120, BLUE),
                                             ("等 300 ms 上报节拍", 120, 300, GRY), ("网络 + 服务端 + 浏览器", 300, 450, PUR)]),
        ("网页 → 屏幕", "",                  [("网络 RTT", 0, 100, PUR), ("轮询 ≤50", 100, 150, YEL),
                                             ("渲染 ≤100", 150, 250, BLUE), ("等回传 + 网页更新", 250, 450, GRY)]),
    ]

    y = 132
    for name, note, segs in rows:
        c.text(270, y + 20, name, 16, TXT, True, anchor="rm")
        for label, a, b, col in segs:
            xa, xb = X(a), X(b)
            if xb - xa < 3: xb = xa + 3
            c.rect(xa, y, xb, y + 40, col, 5)
            if label and xb - xa > 66:
                c.text((xa + xb) / 2, y + 20, label, 12, DARK, anchor="mm")
        if note:
            c.text(X(0) + 2, y - 9, note, 11, (170, 184, 200), anchor="lb")
        y += 84

    c.dash(X(100), 110, X(100), 505, RED, 2)
    c.text(X(100) + 8, 100, "100 ms 人眼“即时”阈值", 12, RED, anchor="lb")

    lx, ly = 290, 556
    for col, lab in [(ORG, "输入/中断"), (BLUE, "本地渲染"), (GRY, "等待周期/回传"), (PUR, "网络与服务端"), (YEL, "任务轮询")]:
        c.rect(lx, ly, lx + 14, ly + 14, col, 3)
        c.text(lx + 20, ly + 7, lab, 12, MUT, anchor="lm")
        lx += 20 + c.tw(lab, 12) + 24

    c.text(290, 600, "合计：本地 ≤120 ms ｜ 到网页 ≈450 ms ｜ 网页回控 ≈450 ms", 13, (170, 184, 200))
    c.save("时序-端到端时延分解.png")

# ---------------------------------------------------------------- 图 2
def fig2():
    c = Cv(1460, 560)
    c.text(40, 30, "图 2  一秒钟内的任务节拍", 24, TXT, True)
    c.text(40, 66, "每个标记 = 该任务的一次执行机会；窗口 0~1000 ms", 14, MUT)

    x0, x1 = 290, 1290
    X = lambda ms: x0 + (ms / 1000.0) * (x1 - x0)

    for ms in range(0, 1001, 100):
        c.line(X(ms), 112, X(ms), 470, GRID, 1)
        c.text(X(ms), 486, str(ms), 12, MUT, anchor="ma")

    c.dash(x1 + 20, 112, x1 + 20, 470, (70, 84, 100), 2)

    def row(y, name, note, period, kind, col, w=1.6):
        c.text(270, y + 14, name, 15, TXT, True, anchor="rm")
        c.text(270, y + 36, note, 11, MUT, anchor="rm")
        c.line(x0, y + 14, x1, y + 14, (46, 58, 74), 1)
        t = 0.0
        while t <= 1000:
            x = X(t)
            if kind == "tick":
                c.line(x, y + 5, x, y + 23, col, w)
            elif kind == "block":
                c.rect(x, y + 4, x + max(2.0, (9 / 1000.0) * (x1 - x0)), y + 24, col, 2)
            elif kind == "dot":
                c.d.ellipse([(x - 4.5) * S, (y + 9) * S, (x + 4.5) * S, (y + 19) * S], fill=col)
            t += period

    row(122, "LVGL 任务", "5 ms · 按键/模式/渲染", 5,   "tick",  BLUE)
    row(192, "触摸采样", "20 ms",                  20,  "tick",  ORG)
    row(262, "界面刷新", "100 ms · 10 fps",        100, "block", YEL)
    row(332, "CLOUD 任务", "50 ms · 收命令",        50,  "tick",  GRN)
    row(402, "遥测上报", "300 ms · PUBLISH",        300, "dot",   PUR)

    for y, lab in [(136, "200 次/s"), (206, "50 次/s"), (276, "10 次/s"), (346, "20 次/s"), (416, "3.3 次/s")]:
        c.text(x1 + 34, y, lab, 12, MUT, anchor="lm")

    c.text(x0, 508, "看门狗 2500 ms：本窗口外。任何任务停摆 2.5 倍于该值，系统复位", 12, RED, anchor="la")
    c.save("时序-任务节拍.png")

# ---------------------------------------------------------------- 图 3
def fig3():
    items = [
        ("CAN 位时间", 2e-6, ORG), ("CAN 单帧 8 字节", 2.2e-4, ORG),
        ("按键扫描", 5e-3, BLUE), ("消抖窗", 15e-3, BLUE), ("触摸采样", 20e-3, BLUE),
        ("CLOUD 任务", 50e-3, BLUE), ("界面刷新", 100e-3, BLUE),
        ("上报周期", 0.3, PUR), ("单击判定上限", 0.6, PUR), ("AT 探测", 0.8, YEL),
        ("报警保持", 1.5, GRN), ("救援等待窗", 1.5, GRN), ("看门狗", 2.5, RED),
        ("测试帧周期", 3.0, GRN), ("网页离线判定", 3.0, GRN), ("服务端重连", 3.0, YEL),
        ("断线重连", 5.0, YEL), ("OTA 搬运 B→A", 5.0, GRN), ("诊断自检", 8.0, GRN),
        ("CIPSTART", 15.0, YEL), ("DHCP 等待", 25.0, YEL), ("心跳 / CWJAP", 30.0, YEL),
        ("救援行超时", 60.0, GRN), ("keepalive", 120.0, YEL), ("broker 判死", 180.0, RED),
    ]
    H = 236 + len(items) * 25
    c = Cv(1460, H)
    c.text(40, 30, "图 3  时序参数总览（对数时间轴）", 24, TXT, True)
    c.text(40, 66, "从 2 µs 到 180 s，跨 8 个数量级；颜色表示所属子系统", 14, MUT)

    x0, x1 = 330, 1290
    lo, hi = -6, 3
    X = lambda v: x0 + ((v - lo) / (hi - lo)) * (x1 - x0)
    ytop = 118
    ybot = ytop + len(items) * 25

    for v, lab in [(-6, "1 µs"), (-5, "10 µs"), (-4, "100 µs"), (-3, "1 ms"),
                   (-2, "10 ms"), (-1, "100 ms"), (0, "1 s"), (1, "10 s"), (2, "100 s")]:
        c.line(X(v), ytop - 8, X(v), ybot + 4, GRID, 1)
        c.text(X(v), ybot + 16, lab, 12, MUT, anchor="ma")

    y = ytop
    for name, sec, col in items:
        v = math.log10(sec)
        c.text(x0 - 18, y + 12, name, 13, TXT, anchor="rm")
        c.line(x0, y + 12, X(v), y + 12, (38, 48, 62), 1)
        c.d.ellipse([(X(v) - 5) * S, (y + 7) * S, (X(v) + 5) * S, (y + 17) * S], fill=col)
        txt = ("%g µs" % round(sec * 1e6)) if sec < 1e-3 else (("%g ms" % round(sec * 1e3, 1)) if sec < 1 else ("%g s" % round(sec, 1)))
        c.text(X(v) + 13, y + 12, txt, 11, MUT, anchor="lm")
        y += 25

    lx, ly = 330, ybot + 58
    for col, lab in [(ORG, "CAN 总线"), (BLUE, "任务/交互"), (PUR, "业务周期"), (YEL, "网络"), (GRN, "OTA/复位"), (RED, "安全阈值")]:
        c.rect(lx, ly - 6, lx + 13, ly + 7, col, 3)
        c.text(lx + 18, ly, lab, 11, MUT, anchor="lm")
        lx += 18 + c.tw(lab, 11) + 22

    c.save("时序-参数总览.png")

fig1(); fig2(); fig3()
