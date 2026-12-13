#!/usr/bin/env python3
"""
生成 ESP32-S3 效果器 UI 预览图（黑化主题：纯黑背景 + 每个效果一个颜色）。
按 ui.cpp 的 320x240 布局绘制，4x 超采样后缩小到 640x480。
不是 LVGL 实际截图，只用于确认视觉风格。
"""
from PIL import Image, ImageDraw, ImageFont

W, H = 320, 240
S = 4

BG = (0x00, 0x00, 0x00)
BG2 = (0x05, 0x05, 0x07)
CARD = (0x0A, 0x0A, 0x0A)
CARD_TOP = (0x12, 0x12, 0x12)
BORDER = (0x2B, 0x2B, 0x2B)
TEXT = (0xF5, 0xF5, 0xF5)
MUTED = (0x8C, 0x8C, 0x8C)
TRACK = (0x15, 0x15, 0x15)
GREEN = (0x34, 0xD3, 0x99)
GRAY = (0x6B, 0x72, 0x80)
WHITE = (0xFF, 0xFF, 0xFF)
BTN = (0x10, 0x10, 0x10)

SLOT_COLORS = [
    (0x4A, 0xDE, 0x80),  # Gate
    (0x22, 0xD3, 0xEE),  # EQ
    (0xFF, 0x6B, 0x3D),  # Drive
    (0xA7, 0x8B, 0xFA),  # Chorus
    (0x60, 0xA5, 0xFA),  # Delay
    (0xF4, 0x72, 0xB6),  # Reverb
    (0xFB, 0xBF, 0x24),  # Cab
]
CHIPS = ["GTE", "EQ", "DRV", "CHR", "DLY", "RVB", "CAB"]
ENABLED = [True, True, True, False, True, True, True]


def blend(c, bg, alpha):
    return tuple(int(c[i] * alpha + bg[i] * (1 - alpha)) for i in range(3))


def font(name, size):
    return ImageFont.truetype("C:/Windows/Fonts/" + name, size * S)


def rounded(draw, box, radius, fill, outline=None, width=1):
    x0, y0, x1, y1 = [v * S for v in box]
    draw.rounded_rectangle([x0, y0, x1, y1], radius=radius * S, fill=fill,
                           outline=outline, width=width * S)


def text(draw, xy, s, f, fill, anchor="la"):
    draw.text((xy[0] * S, xy[1] * S), s, font=f, fill=fill, anchor=anchor)


def main():
    img = Image.new("RGB", (W * S, H * S))
    d = ImageDraw.Draw(img)

    # 黑色背景（极轻微渐变避免死黑）
    for y in range(H * S):
        t = y / (H * S - 1)
        c = tuple(int(BG[i] + (BG2[i] - BG[i]) * t) for i in range(3))
        d.line([(0, y), (W * S, y)], fill=c)

    f_title = font("segoeuib.ttf", 17)
    f_label = font("segoeui.ttf", 10)
    f_preset = font("segoeuib.ttf", 27)
    f_chip = font("segoeuib.ttf", 9)
    f_value = font("segoeuib.ttf", 11)
    f_btn = font("segoeuib.ttf", 13)

    # 顶部
    d.ellipse([12 * S, 8 * S, 20 * S, 16 * S], fill=WHITE)
    text(d, (28, 4), "GUITAR FX", f_title, TEXT)
    rounded(d, (238, 4, 312, 24), 10, blend(GREEN, BG, 0.18), GREEN, 1)
    text(d, (275, 13), "ACTIVE", font("segoeuib.ttf", 9), GREEN, "mm")

    # 预设卡片
    rounded(d, (10, 32, 310, 118), 12, CARD, BORDER, 1)
    text(d, (22, 40), "PRESET", f_label, MUTED)
    text(d, (22, 52), "S3 Rock", f_preset, TEXT)
    text(d, (298, 40), "P1/2", f_label, MUTED, "ra")

    # 效果链：每个效果一个颜色
    x = 22
    for name, on, color in zip(CHIPS, ENABLED, SLOT_COLORS):
        w = 16 + 4 * len(name)
        if on:
            bg = blend(color, CARD, 0.18)
            fg = color
            outline = color
        else:
            bg = (0x15, 0x15, 0x19)
            fg = MUTED
            outline = BORDER
        rounded(d, (x, 90, x + w, 108), 5, bg, outline, 1)
        text(d, (x + w / 2, 99), name, f_chip, fg, "mm")
        x += w + 4

    # CPU 卡片
    rounded(d, (10, 124, 310, 168), 12, CARD, BORDER, 1)
    text(d, (22, 130), "CPU", f_label, MUTED)
    rounded(d, (52, 132, 228, 142), 5, TRACK)
    rounded(d, (52, 132, 137, 142), 5, GREEN)
    text(d, (298, 128), "42.0%", f_value, TEXT, "ra")
    text(d, (22, 150), "HEAP 214KB", f_label, MUTED)
    text(d, (298, 150), "OVR 0", f_label, MUTED, "ra")

    # 主音量
    text(d, (22, 173), "MASTER", f_label, MUTED)
    rounded(d, (72, 177, 272, 183), 3, TRACK)
    rounded(d, (72, 177, 232, 183), 3, WHITE)
    d.ellipse([227 * S, 172 * S, 237 * S, 188 * S], fill=WHITE)
    text(d, (298, 172), "80%", f_value, TEXT, "ra")

    # 底部按钮：黑白灰
    rounded(d, (10, 194, 56, 234), 10, BTN, BORDER, 1)
    d.polygon([(37 * S, 206 * S), (37 * S, 222 * S), (26 * S, 214 * S)], fill=TEXT)

    rounded(d, (62, 194, 258, 234), 10, BTN, (0xE5, 0xE7, 0xEB), 1)
    cx, cy, r = 100, 214, 9
    d.arc([(cx - r) * S, (cy - r) * S, (cx + r) * S, (cy + r) * S], 300, 240, fill=WHITE, width=2 * S)
    d.line([(cx * S, (cy - r - 1) * S), (cx * S, (cy + 1) * S)], fill=WHITE, width=2 * S)
    text(d, (128, 214), "BYPASS", f_btn, TEXT, "lm")

    rounded(d, (264, 194, 310, 234), 10, BTN, BORDER, 1)
    d.polygon([(283 * S, 206 * S), (283 * S, 222 * S), (294 * S, 214 * S)], fill=TEXT)

    out = img.resize((W * 2, H * 2), Image.LANCZOS)
    out.save("ui_mockup.png")
    print("saved ui_mockup.png")


if __name__ == "__main__":
    main()
