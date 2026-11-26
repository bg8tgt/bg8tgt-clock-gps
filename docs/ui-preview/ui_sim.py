# -*- coding: utf-8 -*-
"""UI 预览模拟器：按 ui_widgets.h / clock_view.h / clock_controller.h 的绘制逻辑
用 Pillow 在 320x240 画布上重放，用于在无硬件时检查布局与配色。"""
from PIL import Image, ImageDraw, ImageFont
import math, os

W, H = 320, 240
FONT_DIR = r"C:\Windows\Fonts"

def _font(size):
    for name in ("segoeui.ttf", "arial.ttf", "Tahoma.ttf"):
        p = os.path.join(FONT_DIR, name)
        if os.path.exists(p):
            try: return ImageFont.truetype(p, size)
            except Exception: pass
    return ImageFont.load_default()

F4 = _font(26); F2 = _font(16); F1 = _font(9)

def rgb(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)

def unpack(c):
    r = ((c >> 11) & 0x1F); g = ((c >> 5) & 0x3F); b = c & 0x1F
    return (int(r * 255 / 31), int(g * 255 / 63), int(b * 255 / 31))

def scale(c, num, den):
    r = int(((c >> 11) & 0x1F) * num / den); g = int(((c >> 5) & 0x3F) * num / den); b = int((c & 0x1F) * num / den)
    r = max(0, min(31, r)); g = max(0, min(63, g)); b = max(0, min(31, b))
    return (r << 11) | (g << 5) | b

def dark(c, pct): return scale(c, pct, 100)

def mix(a, b, t):
    ar, ag, ab = (a >> 11) & 0x1F, (a >> 5) & 0x3F, a & 0x1F
    br, bg, bb = (b >> 11) & 0x1F, (b >> 5) & 0x3F, b & 0x1F
    return ((ar + (br - ar) * t // 255) << 11) | ((ag + (bg - ag) * t // 255) << 5) | (ab + (bb - ab) * t // 255)

def isqrt(v):
    s = 0
    while (s + 1) * (s + 1) <= v: s += 1
    return s

def edge_inset(r, dy):
    if dy >= r or r <= 0: return 0
    v = max(0, r * r - (r - dy) * (r - dy))
    return r - isqrt(v)

class Tft:
    def __init__(self):
        self.img = Image.new("RGB", (W, H), (0, 0, 0))
        self.d = ImageDraw.Draw(self.img)
        self.cx = 0
    def fill(self, c): self.d.rectangle([0, 0, W - 1, H - 1], fill=unpack(c))
    def px(self, x, y, c):
        if 0 <= x < W and 0 <= y < H: self.d.point((x, y), fill=unpack(c))
    def hline(self, x, y, w, c):
        if w <= 0: return
        self.d.rectangle([x, y, x + w - 1, y], fill=unpack(c))
    def vline(self, x, y, h, c):
        if h <= 0: return
        self.d.rectangle([x, y, x, y + h - 1], fill=unpack(c))
    def rect(self, x, y, w, h, c):
        if w <= 0 or h <= 0: return
        self.d.rectangle([x, y, x + w - 1, y + h - 1], fill=unpack(c))
    def rrect(self, x, y, w, h, r, c, outline=False):
        box = [x, y, x + w - 1, y + h - 1]
        if outline: self.d.rounded_rectangle(box, radius=r, outline=unpack(c))
        else: self.d.rounded_rectangle(box, radius=r, fill=unpack(c))
    def circle(self, cx, cy, r, c, outline=False):
        box = [cx - r, cy - r, cx + r, cy + r]
        if outline: self.d.ellipse(box, outline=unpack(c))
        else: self.d.ellipse(box, fill=unpack(c))
    def line(self, x0, y0, x1, y1, c): self.d.line([x0, y0, x1, y1], fill=unpack(c))
    def text(self, s, x, y, c, font, datum):
        anc = {"TL": "la", "TC": "ma", "MC": "mm", "ML": "lm", "TR": "ra", "BC": "md", "CC": "mm"}[datum]
        self.d.text((x, y), s, fill=unpack(c), font=font, anchor=anc)

t = Tft()

# ---------- ui_widgets ----------
def grad_rect(x, y, w, h, r, top, bot, gloss=False):
    last = h - 1 if h > 1 else 1
    half = h // 2
    for dy in range(h):
        if dy < r: ins = edge_inset(r, dy)
        elif last - dy < r: ins = edge_inset(r, last - dy)
        else: ins = 0
        c = mix(top, bot, dy * 255 // last)
        if gloss:
            gl = (half - dy) * 80 // (half + 1) if dy < half else 0
            if gl > 0: c = mix(c, 0xFFFF, gl)
        t.hline(x + ins, y + dy, w - 2 * ins, c)

def btn3d(x, y, w, h, r, base, label=None, font=F2, pressed=False, fg=0xFFFF):
    if not pressed:
        t.rrect(x + 1, y + 4, w, h, r, dark(base, 18))
        grad_rect(x, y, w, h, r, mix(base, 0xFFFF, 62), dark(base, 62), True)
        t.rrect(x, y, w, h, r, dark(base, 45), outline=True)
        t.hline(x + r, y, w - 2 * r, mix(base, 0xFFFF, 165))
        t.hline(x + r, y + h - 1, w - 2 * r, dark(base, 40))
    else:
        grad_rect(x, y + 2, w, h, r, dark(base, 52), mix(base, 0xFFFF, 45), False)
        t.rrect(x, y + 2, w, h, r, dark(base, 38), outline=True)
    if label:
        t.text(label, x + w // 2, y + h // 2 + (3 if pressed else 1), fg, font, "MC")

def icon(i, cx, cy, c):
    if i == 0:
        t.circle(cx, cy, 7, c, True); t.line(cx, cy, cx, cy - 5, c); t.line(cx, cy, cx + 4, cy + 2, c); t.circle(cx, cy, 1, c)
    elif i == 1:
        t.circle(cx - 4, cy - 1, 4, c); t.circle(cx + 2, cy - 1, 5, c); t.rect(cx - 7, cy - 1, 15, 5, c); t.circle(cx + 5, cy + 2, 3, c)
    elif i == 2:
        t.circle(cx, cy - 3, 5, c, True); t.circle(cx, cy - 3, 2, c); t.line(cx - 3, cy, cx, cy + 8, c); t.line(cx + 3, cy, cx, cy + 8, c)
    elif i == 3:
        t.circle(cx, cy, 7, c, True); t.circle(cx, cy, 4, c, True); t.circle(cx, cy, 1, c); t.line(cx, cy, cx + 6, cy - 4, c); t.circle(cx + 5, cy - 3, 2, c)
    elif i == 4:
        t.circle(cx, cy, 3, c, True); t.circle(cx, cy, 6, c, True)
        t.vline(cx, cy - 8, 2, c); t.vline(cx, cy + 7, 2, c); t.hline(cx - 8, cy, 2, c); t.hline(cx + 7, cy, 2, c)
        t.line(cx - 6, cy - 6, cx - 4, cy - 4, c); t.line(cx + 6, cy - 6, cx + 4, cy - 4, c)
        t.line(cx - 6, cy + 6, cx - 4, cy + 4, c); t.line(cx + 6, cy + 6, cx + 4, cy + 4, c)
    elif i == 5:
        t.line(cx + 5, cy - 6, cx - 3, cy, c); t.line(cx - 3, cy, cx + 5, cy + 6, c)
    elif i == 6:
        t.circle(cx, cy, 6, c, True); t.vline(cx, cy - 7, 7, c); t.vline(cx - 2, cy - 8, 2, c); t.vline(cx + 2, cy - 8, 2, c)
    elif i == 7:
        t.rrect(cx - 5, cy - 3, 10, 11, 2, c, True); t.hline(cx - 7, cy - 5, 15, c); t.vline(cx - 2, cy - 7, 3, c); t.vline(cx + 2, cy - 7, 3, c)
    elif i == 8:
        for k in range(3):
            t.rect(cx - 7 + k * 3, cy + 4 - k * 5, 3, 3 + k * 5, c)
    elif i == 9:
        t.rrect(cx - 4, cy - 7, 9, 14, 2, c, True); t.hline(cx - 2, cy + 4, 5, c)

def fab(cx, cy, r, base, pressed=False, active=False, ic=0):
    if not pressed:
        t.circle(cx, cy + 3, r, dark(base, 20)); t.circle(cx, cy + 2, r - 1, dark(base, 28))
    top = dark(base, 55) if pressed else mix(base, 0xFFFF, 105)
    bot = mix(base, 0xFFFF, 30) if pressed else dark(base, 62)
    span = 2 * r if 2 * r > 1 else 1
    for dy in range(-r, r + 1):
        half = isqrt(r * r - dy * dy)
        c = mix(top, bot, (dy + r) * 255 // span)
        t.hline(cx - half, cy + dy, half * 2 + 1, c)
    if not pressed:
        t.circle(cx - r // 3, cy - r // 2, 3 if r > 12 else 2, mix(base, 0xFFFF, 190))
        t.circle(cx, cy, r, mix(base, 0xFFFF, 90), True)
    if active:
        t.circle(cx, cy, r + 2, mix(base, 0xFFFF, 200), True)
        t.circle(cx, cy, r + 3, dark(base, 55), True)
    icon(ic, cx, cy + (1 if pressed else 0), 0xFFFF)

def card(x, y, w, h, r, base):
    t.rrect(x + 1, y + 3, w, h, r, dark(base, 84))
    grad_rect(x, y, w, h, r, 0xFFFF, base)
    t.rrect(x, y, w, h, r, dark(base, 80), outline=True)
    t.hline(x + r, y, w - 2 * r, 0xFFFF)

def dots(cx, y, count, active):
    gap = 13; x0 = cx - (count - 1) * gap // 2
    for i in range(count):
        if i == active:
            t.circle(x0 + i * gap, y, 4, 0xFFFF); t.circle(x0 + i * gap, y, 5, rgb(0, 180, 255), True)
        else:
            t.circle(x0 + i * gap, y, 3, rgb(60, 80, 110))

# ---------- clock_view ----------
SEG = [0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F]
DX = [52, 86, 128, 162, 204, 238]
DW, DH, DT = 30, 46, 6
CLK_WHITE = 0xFFFF; CLK_ON = 0x4228; CLK_TITLE = 0x0210
TAG_BJT = 0xFB60; TAG_UTC = 0x04E0

def hdr_color(y): return mix(rgb(10, 26, 64), rgb(0, 96, 150), y * 255 // 22)

def digit(x, y, dv, on, off):
    seg = SEG[dv] if dv < 10 else 0
    w, h, tt = DW, DH, DT
    t.rect(x + tt, y, w - 2 * tt, tt, on if seg & 0x01 else off)
    t.rect(x + w - tt, y + tt, tt, h // 2 - tt, on if seg & 0x02 else off)
    t.rect(x + w - tt, y + h // 2 + tt // 2, tt, h // 2 - tt, on if seg & 0x04 else off)
    t.rect(x + tt, y + h - tt, w - 2 * tt, tt, on if seg & 0x08 else off)
    t.rect(x, y + h // 2 + tt // 2, tt, h // 2 - tt, on if seg & 0x10 else off)
    t.rect(x, y + tt, tt, h // 2 - tt, on if seg & 0x20 else off)
    t.rect(x + tt, y + h // 2 - tt // 2, w - 2 * tt, tt, on if seg & 0x40 else off)

def colon(x, y, c):
    t.rect(x, y + 14, 5, 5, c); t.rect(x, y + 33, 5, 5, c)

def row(y, hh, mm, ss):
    digit(DX[0], y, hh // 10, CLK_ON, CLK_WHITE); digit(DX[1], y, hh % 10, CLK_ON, CLK_WHITE)
    colon(DX[1] + DW + 4, y, CLK_ON)
    digit(DX[2], y, mm // 10, CLK_ON, CLK_WHITE); digit(DX[3], y, mm % 10, CLK_ON, CLK_WHITE)
    colon(DX[3] + DW + 4, y, CLK_ON)
    digit(DX[4], y, ss // 10, CLK_ON, CLK_WHITE); digit(DX[5], y, ss % 10, CLK_ON, CLK_WHITE)

def header(sat=9, fix=True, wifi=True, bat=76, charging=False, page=0):
    for y in range(23): t.hline(0, y, 320, hdr_color(y))
    t.hline(0, 23, 320, rgb(0, 200, 255))
    sc = rgb(0, 240, 120) if fix else (rgb(255, 200, 0) if sat > 0 else rgb(255, 80, 80))
    icon(2, 14, 11, sc)
    t.text(str(sat), 25, 4, sc, F2, "TL")
    wc = rgb(0, 240, 120) if wifi else rgb(255, 90, 90)
    icon(8, 56, 10, wc)
    dots(160, 11, 4, page)
    bx, by, bw, bh = 276, 5, 32, 13
    bc = rgb(0, 200, 255) if charging else (rgb(0, 220, 90) if bat >= 60 else rgb(255, 210, 0))
    t.rrect(bx, by, bw, bh, 3, rgb(160, 190, 220), True)
    t.rect(bx + bw, by + 4, 3, bh - 8, rgb(160, 190, 220))
    fw = (bw - 4) * bat // 100
    if fw > 0: t.rrect(bx + 2, by + 2, fw, bh - 4, 2, bc)
    t.text(str(bat) + "%", bx - 4, by + 4, 0xFFFF, F1, "TR")

def date_line(yr=2026, mo=10, d=23, wd=4):
    t.rect(0, 49, 320, 17, CLK_WHITE)
    ds = "%04d-%02d-%02d" % (yr, mo, d)
    t.text(ds, 8, 50, rgb(60, 70, 95), F2, "TL")
    bw = 80  # TFT_eSPI font2 等宽近似
    t.rect(int(12 + bw), 50, 16, 16, rgb(230, 140, 0))
    t.rect(int(30 + bw), 50, 16, 16, rgb(230, 140, 0))
    t.text("GPS SYNC", 312, 53, rgb(0, 170, 110), F1, "TR")

def dock(active_page=0, pressed=-1):
    card(14, 182, 292, 46, 23, rgb(232, 236, 244))
    colors = [rgb(16, 185, 110), rgb(41, 150, 255), rgb(255, 165, 0), rgb(150, 95, 225), rgb(96, 108, 132)]
    icons = [0, 1, 2, 3, 4]
    xs = [44, 100, 156, 212, 268]
    for i in range(5):
        fab(xs[i], 206, 17, colors[i], pressed == i, i < 4 and i == active_page, icons[i])

def clock_page(page=0):
    t.fill(CLK_WHITE)
    t.text("BG8TGT", 160, 24, CLK_TITLE, F4, "TC")
    t.text("BJT", 6, 86, TAG_BJT, F2, "TL")
    t.text("UTC", 6, 144, TAG_UTC, F2, "TL")
    header(page=page)
    date_line()
    row(70, 14, 36, 52)
    row(128, 6, 36, 52)
    dock(active_page=page)

def menu_page(pressed_idx=-1):
    t.fill(rgb(12, 16, 30))
    grad_rect(0, 0, 320, 240, 0, rgb(20, 28, 52), rgb(8, 10, 20))
    btn3d(8, 6, 304, 34, 12, rgb(0, 120, 170))
    t.text("MENU", 160, 23, 0xFFFF, F2, "MC")
    labels = ["Clock", "Weather", "GPS", "Touch", "Phone", "Delete", "Title", "Power", "Cancel"]
    ics = [0, 1, 2, 8, 9, 7, 4, 6, 5]
    cols = [rgb(0, 155, 95), rgb(32, 110, 220), rgb(220, 125, 0), rgb(0, 150, 170),
            rgb(122, 72, 200), rgb(200, 55, 55), rgb(170, 120, 0), rgb(60, 66, 80), rgb(105, 112, 125)]
    cw, chh, gx, gy, sx, sy = 98, 52, 7, 7, 8, 50
    for i in range(9):
        r, c = i // 3, i % 3
        x = sx + c * (cw + gx); y = sy + r * (chh + gy)
        btn3d(x, y, cw, chh, 8, cols[i], None, F1, pressed_idx == i)
        icon(ics[i], x + cw // 2, y + chh // 2 - 8 + (2 if pressed_idx == i else 0), 0xFFFF)
        t.text(labels[i], x + cw // 2, y + chh - 15 + (2 if pressed_idx == i else 0), 0xFFFF, F1, "TC")
    t.rect(0, 224, 320, 16, rgb(12, 16, 30))
    t.text("OTA  http://192.168.1.37/update", 160, 231, rgb(0, 230, 140), F1, "MC")

out = r"D:\deepseek\_verify"
t.__init__(); clock_page(0); t.img.resize((640, 480), Image.NEAREST).save(os.path.join(out, "ui_clock.png"))
t.__init__(); menu_page(4); t.img.resize((640, 480), Image.NEAREST).save(os.path.join(out, "ui_menu.png"))
print("ok")