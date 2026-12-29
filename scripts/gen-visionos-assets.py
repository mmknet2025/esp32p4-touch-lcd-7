#!/usr/bin/env python3
"""Generate VisionOS Spatial Glass LVGL 9.6 assets for p4-tablet-os (firmware/tablet-os)."""

import math
import os
import struct
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

REPO_ROOT = Path(__file__).resolve().parent.parent
ASSETS_DIR = REPO_ROOT / "firmware/tablet-os/main/assets"
_WALLPAPER_CANDIDATES = (
    Path("/home/mmknet/workspace/gen/snowlake_v12.png"),
    Path("/home/mmknet/workspace/ui-prototypes/esp32-p4-visionos-glass-20261202/snowlake_v12.png"),
)
WALLPAPER_SRC = next((p for p in _WALLPAPER_CANDIDATES if p.exists()), _WALLPAPER_CANDIDATES[0])
_THIN_CANDIDATES = (
    Path("/usr/share/fonts/truetype/ibm-plex/IBMPlexSans-Regular.ttf"),
    Path("/usr/share/fonts/noto/NotoSans-Regular.ttf"),
    Path("/usr/share/fonts/TTF/DejaVuSans.ttf"),
)
_CJK_CANDIDATES = (
    Path("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"),
    Path("/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"),
    Path.home() / ".local/share/fonts/MapleMono-NF-CN/MapleMono-NF-CN-Regular.ttf",
    Path.home() / ".local/share/fonts/MapleMono-NF-CN/MapleMono-NF-CN-ExtraBold.ttf",
)
THIN_FONT_PATH = next((p for p in _THIN_CANDIDATES if p.exists()), _THIN_CANDIDATES[0])
CJK_FONT_PATH = next((p for p in _CJK_CANDIDATES if p.exists()), _CJK_CANDIDATES[0])

ASSETS_DIR.mkdir(parents=True, exist_ok=True)


def generate_wallpaper_rgb565():
    if not WALLPAPER_SRC.exists():
        raise FileNotFoundError(f"Source wallpaper missing: {WALLPAPER_SRC}")
    BAYER4 = (
        (0, 8, 2, 10),
        (12, 4, 14, 6),
        (3, 11, 1, 9),
        (15, 7, 13, 5),
    )
    im = Image.open(WALLPAPER_SRC).convert("RGB")
    if im.size != (1280, 720):
        im = im.resize((1280, 720), Image.Resampling.LANCZOS)
    out_path = ASSETS_DIR / "wp_snowlake_v12.rgb565"
    raw = bytearray(1280 * 720 * 2)
    px = im.getdata()
    idx = 0
    for pos, (r, g, b) in enumerate(px):
        x = pos % 1280
        y = pos // 1280
        d = (BAYER4[y & 3][x & 3] / 16.0) - 0.5
        r5 = max(0, min(31, int(round(r * 31.0 / 255.0 + d))))
        g6 = max(0, min(63, int(round(g * 63.0 / 255.0 + d))))
        b5 = max(0, min(31, int(round(b * 31.0 / 255.0 + d))))
        val = (r5 << 11) | (g6 << 5) | b5
        raw[idx] = val & 0xFF
        raw[idx + 1] = (val >> 8) & 0xFF
        idx += 2
    out_path.write_bytes(raw)
    print(f"Generated {out_path} ({len(raw)} bytes)")


def make_canvas(size, scale=4):
    s = size * scale
    im = Image.new("L", (s, s), 0)
    d = ImageDraw.Draw(im)
    return im, d, scale


def finish_canvas(im, size):
    im_small = im.resize((size, size), Image.Resampling.LANCZOS)
    alphas = list(im_small.getdata())
    buf = bytearray(size * size * 4)
    for i, a in enumerate(alphas):
        o = i * 4
        if a == 0:
            continue
        buf[o] = 255
        buf[o + 1] = 255
        buf[o + 2] = 255
        buf[o + 3] = a
    return bytes(buf)


def draw_thick_arc(d, cx, cy, r, deg_start, deg_end, width, steps=48):
    pts = []
    for i in range(steps + 1):
        ang = math.radians(deg_start + (deg_end - deg_start) * i / steps)
        pts.append((cx + math.cos(ang) * r, cy + math.sin(ang) * r))
    d.line(pts, fill=255, width=width, joint="curve")


def draw_round_line(d, p1, p2, w):
    d.line([p1, p2], fill=255, width=w)
    r = w * 0.48
    for x, y in (p1, p2):
        d.ellipse([x - r, y - r, x + r, y + r], fill=255)


def render_icons():
    icons = {}

    # 1. Dock Weather (46x46): Sun arc behind cloud
    sz = 46
    im, d, sc = make_canvas(sz)
    u = (sz * sc) / 24.0
    sw = max(2, round(1.55 * u))
    draw_thick_arc(d, 15.8 * u, 9.6 * u, 3.6 * u, -165, 35, sw)
    # Cloud outline
    cloud_pts = [
        (6.5 * u, 18.5 * u), (16.7 * u, 18.5 * u),
        (18.8 * u, 18.2 * u), (20.1 * u, 16.6 * u), (20.0 * u, 14.4 * u),
        (18.9 * u, 12.5 * u), (16.8 * u, 11.7 * u),
        (15.6 * u, 8.7 * u), (12.4 * u, 7.6 * u), (9.4 * u, 8.8 * u), (7.9 * u, 11.2 * u),
        (5.2 * u, 11.7 * u), (3.8 * u, 14.0 * u), (4.2 * u, 16.8 * u), (6.5 * u, 18.5 * u)
    ]
    d.line(cloud_pts, fill=255, width=sw, joint="curve")
    icons["ico_dock_weather"] = (sz, finish_canvas(im, sz))

    # 2. Dock Wallpaper (46x46): Back frame + front frame with sun + twin peaks
    im, d, sc = make_canvas(sz)
    u = (sz * sc) / 24.0
    sw = max(2, round(1.5 * u))
    # Back top-left L-frame
    d.rounded_rectangle([3.0 * u, 3.0 * u, 17.5 * u, 17.5 * u], radius=2.2 * u, outline=255, width=sw)
    # Clear inside front rect before drawing front rect
    d.rounded_rectangle([6.8 * u, 6.8 * u, 21.0 * u, 21.0 * u], radius=2.5 * u, fill=0, outline=255, width=sw)
    d.ellipse([9.3 * u, 9.6 * u, 12.1 * u, 12.4 * u], fill=255)
    d.polygon([(7.6 * u, 19.6 * u), (11.4 * u, 15.0 * u), (13.7 * u, 17.5 * u), (16.5 * u, 13.4 * u), (20.2 * u, 19.6 * u)], fill=255)
    icons["ico_dock_wallpaper"] = (sz, finish_canvas(im, sz))

    # 3. Dock Hermes (46x46): Rounded terminal box + >_
    im, d, sc = make_canvas(sz)
    u = (sz * sc) / 24.0
    sw = max(2, round(1.55 * u))
    d.rounded_rectangle([2.6 * u, 4.2 * u, 21.4 * u, 19.8 * u], radius=3.3 * u, outline=255, width=sw)
    draw_round_line(d, (6.2 * u, 8.0 * u), (9.0 * u, 10.3 * u), sw)
    draw_round_line(d, (9.0 * u, 10.3 * u), (6.2 * u, 12.6 * u), sw)
    draw_round_line(d, (9.8 * u, 13.2 * u), (13.5 * u, 13.2 * u), sw)
    icons["ico_dock_hermes"] = (sz, finish_canvas(im, sz))

    # 4. Dock Music (46x46): Vinyl disc + 2 groove arcs + thick center ring
    im, d, sc = make_canvas(sz)
    u = (sz * sc) / 24.0
    sw = max(2, round(1.55 * u))
    d.ellipse([2.8 * u, 2.8 * u, 21.2 * u, 21.2 * u], outline=255, width=sw)
    draw_thick_arc(d, 12 * u, 12 * u, 5.8 * u, 195, 255, sw)
    draw_thick_arc(d, 12 * u, 12 * u, 5.8 * u, 15, 75, sw)
    d.ellipse([8.6 * u, 8.6 * u, 15.4 * u, 15.4 * u], outline=255, width=round(2.4 * u))
    icons["ico_dock_music"] = (sz, finish_canvas(im, sz))

    # 5. Dock Home (46x46): Pitched roof + chimney + walls + doorway
    im, d, sc = make_canvas(sz)
    u = (sz * sc) / 24.0
    sw = max(2, round(1.55 * u))
    draw_round_line(d, (3.5 * u, 11.2 * u), (12.0 * u, 4.2 * u), sw)
    draw_round_line(d, (12.0 * u, 4.2 * u), (20.5 * u, 11.2 * u), sw)
    draw_round_line(d, (15.8 * u, 7.2 * u), (15.8 * u, 4.8 * u), sw)
    draw_round_line(d, (15.8 * u, 4.8 * u), (18.0 * u, 4.8 * u), sw)
    draw_round_line(d, (18.0 * u, 4.8 * u), (18.0 * u, 9.0 * u), sw)
    d.line([(6.2 * u, 9.4 * u), (6.2 * u, 20.0 * u), (17.8 * u, 20.0 * u), (17.8 * u, 9.4 * u)], fill=255, width=sw, joint="curve")
    d.line([(10.2 * u, 20.0 * u), (10.2 * u, 14.8 * u), (13.8 * u, 14.8 * u), (13.8 * u, 20.0 * u)], fill=255, width=sw, joint="curve")
    icons["ico_dock_home"] = (sz, finish_canvas(im, sz))

    # Helper for 28x28 icons
    s28 = 28

    # 6. Wi-Fi (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.9 * u))
    draw_thick_arc(d, 12 * u, 18.5 * u, 12.0 * u, 226, 314, sw)
    draw_thick_arc(d, 12 * u, 18.5 * u, 8.2 * u, 226, 314, sw)
    draw_thick_arc(d, 12 * u, 18.5 * u, 4.5 * u, 226, 314, sw)
    d.ellipse([10.5 * u, 17.5 * u, 13.5 * u, 20.5 * u], fill=255)
    icons["ico_cc_wifi"] = (s28, finish_canvas(im, s28))

    # 7. Hardware Chip (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    d.rounded_rectangle([6 * u, 6 * u, 18 * u, 18 * u], radius=2 * u, outline=255, width=sw)
    d.rectangle([9.5 * u, 9.5 * u, 14.5 * u, 14.5 * u], outline=255, width=sw)
    for k in (9.5, 14.5):
        draw_round_line(d, (k * u, 3 * u), (k * u, 6 * u), sw)
        draw_round_line(d, (k * u, 18 * u), (k * u, 21 * u), sw)
        draw_round_line(d, (3 * u, k * u), (6 * u, k * u), sw)
        draw_round_line(d, (18 * u, k * u), (21 * u, k * u), sw)
    icons["ico_cc_hw"] = (s28, finish_canvas(im, s28))

    # 8. Wallpaper button (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    d.rounded_rectangle([4 * u, 6 * u, 17 * u, 18 * u], radius=2.2 * u, outline=255, width=sw)
    draw_round_line(d, (8 * u, 3.5 * u), (19.5 * u, 3.5 * u), sw)
    draw_round_line(d, (19.5 * u, 3.5 * u), (19.5 * u, 15.5 * u), sw)
    d.polygon([(5.5 * u, 16.5 * u), (9.2 * u, 12.6 * u), (11.5 * u, 15.0 * u), (13.6 * u, 13.0 * u), (16.0 * u, 16.5 * u)], fill=255)
    icons["ico_cc_wp"] = (s28, finish_canvas(im, s28))

    # 9. Mic ON & Mic OFF (28x28)
    for name, muted in (("ico_cc_mic", False), ("ico_cc_mic_off", True)):
        im, d, sc = make_canvas(s28)
        u = (s28 * sc) / 24.0
        sw = max(2, round(1.8 * u))
        d.rounded_rectangle([9 * u, 3 * u, 15 * u, 14.5 * u], radius=3 * u, outline=255, width=sw)
        draw_thick_arc(d, 12 * u, 11.5 * u, 6.2 * u, 0, 180, sw)
        draw_round_line(d, (12 * u, 17.7 * u), (12 * u, 21.2 * u), sw)
        if muted:
            draw_round_line(d, (3.5 * u, 3.5 * u), (20.5 * u, 20.5 * u), round(2.1 * u))
        icons[name] = (s28, finish_canvas(im, s28))

    # 10. Bell / Chime (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    draw_thick_arc(d, 12 * u, 9.5 * u, 5.8 * u, 180, 360, sw)
    d.line([(6.2 * u, 9.5 * u), (4.5 * u, 17 * u), (19.5 * u, 17 * u), (17.8 * u, 9.5 * u)], fill=255, width=sw, joint="curve")
    draw_thick_arc(d, 12 * u, 18.8 * u, 2.0 * u, 0, 180, sw)
    icons["ico_cc_chime"] = (s28, finish_canvas(im, s28))

    # 11. Headphones / Ducking (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    draw_thick_arc(d, 12 * u, 12 * u, 7.6 * u, 180, 360, sw)
    d.rounded_rectangle([4 * u, 12.5 * u, 8.2 * u, 19.5 * u], radius=1.8 * u, outline=255, width=sw)
    d.rounded_rectangle([15.8 * u, 12.5 * u, 20 * u, 19.5 * u], radius=1.8 * u, outline=255, width=sw)
    icons["ico_cc_duck"] = (s28, finish_canvas(im, s28))

    # 12. Mute Speaker (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    d.polygon([(3.5 * u, 9.2 * u), (7 * u, 9.2 * u), (11.5 * u, 5.2 * u), (11.5 * u, 18.8 * u), (7 * u, 14.8 * u), (3.5 * u, 14.8 * u)], outline=255, width=sw)
    draw_round_line(d, (15.2 * u, 9.2 * u), (20.8 * u, 14.8 * u), sw)
    draw_round_line(d, (20.8 * u, 9.2 * u), (15.2 * u, 14.8 * u), sw)
    icons["ico_cc_mute"] = (s28, finish_canvas(im, s28))

    # 13. Sleep Moon (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    d.ellipse([4 * u, 4 * u, 20 * u, 20 * u], fill=255)
    d.ellipse([8.8 * u, 2.2 * u, 22.8 * u, 16.2 * u], fill=0)
    icons["ico_cc_sleep"] = (s28, finish_canvas(im, s28))

    # 14. Dock Timer Clock (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    d.ellipse([3.5 * u, 3.5 * u, 20.5 * u, 20.5 * u], outline=255, width=sw)
    draw_round_line(d, (12 * u, 7.5 * u), (12 * u, 12 * u), sw)
    draw_round_line(d, (12 * u, 12 * u), (15.2 * u, 14 * u), sw)
    icons["ico_cc_timer"] = (s28, finish_canvas(im, s28))

    # 15. Glow Sparkles & Sun (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    d.ellipse([8 * u, 8 * u, 16 * u, 16 * u], fill=255)
    for ang in range(0, 360, 45):
        rad = math.radians(ang)
        draw_round_line(d, (12 * u + math.cos(rad) * 6.4 * u, 12 * u + math.sin(rad) * 6.4 * u),
                        (12 * u + math.cos(rad) * 9.6 * u, 12 * u + math.sin(rad) * 9.6 * u), sw)
    icons["ico_cc_sun"] = (s28, finish_canvas(im, s28))

    # 15b. Weather status icons (28x28 fine-line white vectors)
    # Moon crescent (clean silhouette cutout)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    m_mask = Image.new("L", im.size, 0)
    mmd = ImageDraw.Draw(m_mask)
    mmd.ellipse([4.5 * u, 4.0 * u, 19.5 * u, 19.0 * u], fill=255)
    mmd.ellipse([9.2 * u, 2.4 * u, 22.8 * u, 16.0 * u], fill=0)
    icons["ico_wx_moon"] = (s28, finish_canvas(m_mask, s28))

    # Partly cloudy (sun arc behind cloud outline)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.7 * u))
    draw_thick_arc(d, 15.6 * u, 9.2 * u, 3.7 * u, -165, 35, sw)
    for ang in (-110, -65, -20, 20):
        rad = math.radians(ang)
        draw_round_line(
            d,
            (15.6 * u + math.cos(rad) * 5.2 * u, 9.2 * u + math.sin(rad) * 5.2 * u),
            (15.6 * u + math.cos(rad) * 6.5 * u, 9.2 * u + math.sin(rad) * 6.5 * u),
            sw,
        )
    p_cloud_pts = [
        (6.4 * u, 19.0 * u), (16.8 * u, 19.0 * u),
        (19.0 * u, 18.6 * u), (20.4 * u, 16.9 * u), (20.2 * u, 14.6 * u),
        (19.0 * u, 12.6 * u), (16.8 * u, 11.8 * u),
        (15.5 * u, 8.7 * u), (12.2 * u, 7.6 * u), (9.1 * u, 8.9 * u), (7.6 * u, 11.3 * u),
        (4.8 * u, 11.9 * u), (3.4 * u, 14.3 * u), (3.9 * u, 17.2 * u), (6.4 * u, 19.0 * u),
    ]
    d.line(p_cloud_pts, fill=255, width=sw, joint="curve")
    icons["ico_wx_partly"] = (s28, finish_canvas(im, s28))

    # Overcast / Cloud
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    c_cloud_pts = [
        (6.2 * u, 17.4 * u), (17.2 * u, 17.4 * u),
        (19.5 * u, 17.0 * u), (21.0 * u, 15.1 * u), (20.8 * u, 12.6 * u),
        (19.5 * u, 10.5 * u), (17.1 * u, 9.7 * u),
        (15.7 * u, 6.4 * u), (12.2 * u, 5.2 * u), (8.9 * u, 6.6 * u), (7.3 * u, 9.2 * u),
        (4.5 * u, 9.9 * u), (3.0 * u, 12.5 * u), (3.6 * u, 15.6 * u), (6.2 * u, 17.4 * u),
    ]
    d.line(c_cloud_pts, fill=255, width=sw, joint="curve")
    icons["ico_wx_cloud"] = (s28, finish_canvas(im, s28))

    # Rain (cloud shifted up + 3 rounded diagonal drops)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.75 * u))
    r_cloud_pts = [(x, y - 2.3 * u) for (x, y) in c_cloud_pts]
    d.line(r_cloud_pts, fill=255, width=sw, joint="curve")
    for rx in (8.0, 12.0, 16.0):
        draw_round_line(d, (rx * u, 17.5 * u), ((rx - 1.4) * u, 21.0 * u), sw)
    icons["ico_wx_rain"] = (s28, finish_canvas(im, s28))

    # Snow (6-arm crisp snowflake with V-ticks)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.65 * u))
    cx, cy = 12.0 * u, 12.0 * u
    for deg in (0, 60, 120):
        rad = math.radians(deg)
        dx, dy = math.cos(rad) * 7.8 * u, math.sin(rad) * 7.8 * u
        draw_round_line(d, (cx - dx, cy - dy), (cx + dx, cy + dy), sw)
        for sign in (-1.0, 1.0):
            bx = cx + sign * math.cos(rad) * 5.2 * u
            by = cy + sign * math.sin(rad) * 5.2 * u
            for twig in (-38, 38):
                trad = math.radians(deg + twig)
                draw_round_line(d, (bx, by), (bx + sign * math.cos(trad) * 2.5 * u, by + sign * math.sin(trad) * 2.5 * u), sw)
    icons["ico_wx_snow"] = (s28, finish_canvas(im, s28))

    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    for ang in range(0, 360, 45):
        rad = math.radians(ang)
        draw_round_line(d, (12 * u + math.cos(rad) * 4.5 * u, 12 * u + math.sin(rad) * 4.5 * u),
                        (12 * u + math.cos(rad) * 9.2 * u, 12 * u + math.sin(rad) * 9.2 * u), sw)
    icons["ico_cc_glow"] = (s28, finish_canvas(im, s28))

    # 16. Volume Speaker (28x28)
    im, d, sc = make_canvas(s28)
    u = (s28 * sc) / 24.0
    sw = max(2, round(1.8 * u))
    d.polygon([(3.2 * u, 9.2 * u), (7 * u, 9.2 * u), (11.5 * u, 5.2 * u), (11.5 * u, 18.8 * u), (7 * u, 14.8 * u), (3.2 * u, 14.8 * u)], outline=255, width=sw)
    draw_thick_arc(d, 11.5 * u, 12 * u, 4.5 * u, -42, 42, sw)
    draw_thick_arc(d, 11.5 * u, 12 * u, 8.0 * u, -42, 42, sw)
    icons["ico_cc_vol"] = (s28, finish_canvas(im, s28))

    # 17. Beamed Eighth-Note (24x24) — exact same icon for Music App bottom-right & Mini Card top-right!
    s24 = 24
    im, d, sc = make_canvas(s24)
    u = (s24 * sc) / 24.0
    sw = max(2, round(1.9 * u))
    d.ellipse([3.2 * u, 15.6 * u, 9.2 * u, 20.8 * u], fill=255)
    d.ellipse([14.6 * u, 13.4 * u, 20.6 * u, 18.6 * u], fill=255)
    draw_round_line(d, (8.5 * u, 17.8 * u), (8.5 * u, 5.4 * u), sw)
    draw_round_line(d, (19.9 * u, 15.6 * u), (19.9 * u, 3.6 * u), sw)
    d.polygon([(7.8 * u, 4.4 * u), (20.6 * u, 2.4 * u), (20.6 * u, 5.6 * u), (7.8 * u, 7.6 * u)], fill=255)
    icons["ico_pip_toggle"] = (s24, finish_canvas(im, s24))

    # 18. Media Prev / Next / Play / Pause (24x24)
    im, d, sc = make_canvas(s24)
    u = (s24 * sc) / 24.0
    d.polygon([(11 * u, 19 * u), (2 * u, 12 * u), (11 * u, 5 * u)], fill=255)
    d.polygon([(22 * u, 19 * u), (13 * u, 12 * u), (22 * u, 5 * u)], fill=255)
    icons["ico_media_prev"] = (s24, finish_canvas(im, s24))

    im, d, sc = make_canvas(s24)
    u = (s24 * sc) / 24.0
    d.polygon([(13 * u, 19 * u), (22 * u, 12 * u), (13 * u, 5 * u)], fill=255)
    d.polygon([(2 * u, 19 * u), (11 * u, 12 * u), (2 * u, 5 * u)], fill=255)
    icons["ico_media_next"] = (s24, finish_canvas(im, s24))

    im, d, sc = make_canvas(s24)
    u = (s24 * sc) / 24.0
    d.polygon([(7 * u, 4 * u), (20 * u, 12 * u), (7 * u, 20 * u)], fill=255)
    icons["ico_media_play"] = (s24, finish_canvas(im, s24))

    im, d, sc = make_canvas(s24)
    u = (s24 * sc) / 24.0
    d.rounded_rectangle([6 * u, 4 * u, 10.2 * u, 20 * u], radius=1 * u, fill=255)
    d.rounded_rectangle([13.8 * u, 4 * u, 18 * u, 20 * u], radius=1 * u, fill=255)
    icons["ico_media_pause"] = (s24, finish_canvas(im, s24))

    # Write visionos_assets.h
    h_lines = [
        "#pragma once",
        "#include \"lvgl.h\"",
        "#ifdef __cplusplus",
        "extern \"C\" {",
        "#endif",
        "",
        "extern const lv_image_dsc_t wp_snowlake_v12_dsc;",
    ]
    for name in icons:
        h_lines.append(f"extern const lv_image_dsc_t {name};")
    h_lines += [
        "",
        "extern const lv_font_t font_clock_thin_84;",
        "extern const lv_font_t font_date_28;",
        "extern const lv_font_t font_temp_36;",
        "",
        "#ifdef __cplusplus",
        "}",
        "#endif",
        "",
    ]
    (ASSETS_DIR / "visionos_assets.h").write_text("\n".join(h_lines), encoding="utf-8")

    # Write visionos_icons.c
    c_lines = [
        "#include \"visionos_assets.h\"",
        "",
        "extern const uint8_t wp_snowlake_v12_rgb565_start[] asm(\"_binary_wp_snowlake_v12_rgb565_start\");",
        "extern const uint8_t wp_snowlake_v12_rgb565_end[]   asm(\"_binary_wp_snowlake_v12_rgb565_end\");",
        "",
        "const lv_image_dsc_t wp_snowlake_v12_dsc = {",
        "    .header.cf = LV_COLOR_FORMAT_RGB565,",
        "    .header.magic = LV_IMAGE_HEADER_MAGIC,",
        "    .header.w = 1280,",
        "    .header.h = 720,",
        "    .data_size = 1280U * 720U * 2U,",
        "    .data = wp_snowlake_v12_rgb565_start,",
        "};",
        "",
    ]
    for name, (dim, raw) in icons.items():
        c_lines.append(f"static const LV_ATTRIBUTE_MEM_ALIGN uint8_t {name}_map[] = {{")
        for off in range(0, len(raw), 24):
            chunk = raw[off:off + 24]
            c_lines.append("    " + ",".join(f"0x{b:02x}" for b in chunk) + ",")
        c_lines.append("};")
        c_lines.append(f"const lv_image_dsc_t {name} = {{")
        c_lines.append("    .header.cf = LV_COLOR_FORMAT_ARGB8888,")
        c_lines.append("    .header.magic = LV_IMAGE_HEADER_MAGIC,")
        c_lines.append(f"    .header.w = {dim},")
        c_lines.append(f"    .header.h = {dim},")
        c_lines.append(f"    .data_size = {len(raw)}U,")
        c_lines.append(f"    .data = {name}_map,")
        c_lines.append("};")
        c_lines.append("")
    (ASSETS_DIR / "visionos_icons.c").write_text("\n".join(c_lines), encoding="utf-8")
    print(f"Generated {len(icons)} icons in {ASSETS_DIR / 'visionos_icons.c'}")


def generate_thin_clock_font():
    font_size = 84
    font = ImageFont.truetype(str(THIN_FONT_PATH), font_size)
    ascent, descent = font.getmetrics()
    chars = ["0", "1", "2", "3", "4", "5", "6", "7", "8", "9", ":", "\u00b0"]
    # Sort by unicode codepoint for LVGL binary search
    chars.sort(key=ord)

    bitmap_bytes = bytearray()
    glyph_dscs = [
        "    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 reserved */,"
    ]
    max_top = 0
    min_bot = 0

    for ch in chars:
        bbox = font.getbbox(ch)
        adv = font.getlength(ch)
        x0, y0, x1, y1 = bbox
        w = max(1, x1 - x0)
        h = max(1, y1 - y0)
        canvas = Image.new("L", (w, h), 0)
        d = ImageDraw.Draw(canvas)
        d.text((-x0, -y0), ch, fill=255, font=font)
        # In PIL, y=0 is top of line at ascent above baseline:
        # ofs_y in LVGL is distance from baseline to bottom of glyph box (upward positive)
        ofs_x = x0
        ofs_y = ascent - y1
        max_top = max(max_top, ascent - y0)
        min_bot = min(min_bot, ofs_y)

        bmp_idx = len(bitmap_bytes)
        px = list(canvas.getdata())
        # Pack 4bpp (2 pixels per byte, MSB first)
        nibble_pair = 0
        has_high = False
        for a in px:
            nib = (a + 8) >> 4
            if nib > 15:
                nib = 15
            if not has_high:
                nibble_pair = nib << 4
                has_high = True
            else:
                bitmap_bytes.append(nibble_pair | nib)
                has_high = False
        if has_high:
            bitmap_bytes.append(nibble_pair)

        adv_w_fp = int(round(adv * 16))
        glyph_dscs.append(
            f"    {{.bitmap_index = {bmp_idx}, .adv_w = {adv_w_fp}, .box_w = {w}, .box_h = {h}, .ofs_x = {ofs_x}, .ofs_y = {ofs_y}}},"
        )

    line_height = max_top - min_bot
    base_line = -min_bot

    # Two cmaps: '0'..':' (0x30..0x3A, 11 glyphs) and '°' (0x00B0, 1 glyph)
    c = [
        "#include \"lvgl.h\"",
        "#include \"visionos_assets.h\"",
        "",
        "static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {",
    ]
    for off in range(0, len(bitmap_bytes), 24):
        chunk = bitmap_bytes[off:off + 24]
        c.append("    " + ",".join(f"0x{b:02x}" for b in chunk) + ",")
    c.append("};")
    c.append("")
    c.append("static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {")
    c.extend(glyph_dscs)
    c.append("};")
    c.append("")
    c.append("static const lv_font_fmt_txt_cmap_t cmaps[] = {")
    c.append("    {")
    c.append("        .range_start = 48, .range_length = 11, .glyph_id_start = 1,")
    c.append("        .unicode_list = NULL, .glyph_id_ofs_list = NULL, .list_length = 0, .type = LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY")
    c.append("    },")
    c.append("    {")
    c.append("        .range_start = 176, .range_length = 1, .glyph_id_start = 12,")
    c.append("        .unicode_list = NULL, .glyph_id_ofs_list = NULL, .list_length = 0, .type = LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY")
    c.append("    },")
    c.append("};")
    c.append("")
    c.append("static const lv_font_fmt_txt_dsc_t font_dsc = {")
    c.append("    .glyph_bitmap = glyph_bitmap,")
    c.append("    .glyph_dsc = glyph_dsc,")
    c.append("    .cmaps = cmaps,")
    c.append("    .kern_dsc = NULL,")
    c.append("    .kern_scale = 0,")
    c.append("    .cmap_num = 2,")
    c.append("    .bpp = 4,")
    c.append("    .kern_classes = 0,")
    c.append("    .bitmap_format = 0,")
    c.append("};")
    c.append("")
    c.append("const lv_font_t font_clock_thin_84 = {")
    c.append("    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,")
    c.append("    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,")
    c.append(f"    .line_height = {line_height},")
    c.append(f"    .base_line = {base_line},")
    c.append("#if LV_VERSION_CHECK(9, 6, 0) || LVGL_VERSION_MAJOR >= 10")
    c.append(f"    .cap_height = {ascent},")
    c.append(f"    .x_height = {int(ascent * 0.72)},")
    c.append("#endif")
    c.append("    .subpx = LV_FONT_SUBPX_NONE,")
    c.append("    .underline_position = -2,")
    c.append("    .underline_thickness = 1,")
    c.append("#if LV_VERSION_CHECK(9, 3, 0)")
    c.append("    .static_bitmap = 1,")
    c.append("#endif")
    c.append("    .dsc = &font_dsc,")
    c.append("    .fallback = &lv_font_montserrat_32,")
    c.append("    .user_data = NULL,")
    c.append("};")
    c.append("")

    out_path = ASSETS_DIR / "font_clock_thin_84.c"
    extra_c = []
    extra_c.extend(build_sparse_font_c(
        "font_date_28",
        [(c, ImageFont.truetype(str(CJK_FONT_PATH), 24, index=2)) for c in " 0123456789一二三四五六日月星期"],
        "&font_puhui_20_4",
        extern_decl="LV_FONT_DECLARE(font_puhui_20_4);",
    ))
    extra_c.extend(build_sparse_font_c(
        "font_temp_36",
        [(c, ImageFont.truetype(str(THIN_FONT_PATH), 26)) for c in "-0123456789\u00b0"],
        "&lv_font_montserrat_32",
    ))
    out_path.write_text("\n".join(c + extra_c), encoding="utf-8")
    print(f"Generated {out_path} ({len(bitmap_bytes)} clock bytes + font_date_28 + font_temp_36)")


def build_sparse_font_c(var_name, char_font_pairs, fallback_expr, extern_decl=None):
    pairs = sorted(char_font_pairs, key=lambda x: ord(x[0]))
    bitmap_bytes = bytearray()
    glyph_dscs = [
        "    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* id = 0 */,"
    ]
    max_top = 0
    min_bot = 0
    cap_ascent = 0
    for ch, fnt in pairs:
        ascent, _ = fnt.getmetrics()
        cap_ascent = max(cap_ascent, ascent)
        adv = fnt.getlength(ch)
        adv_w_fp = int(round(adv * 16))
        if ch == " ":
            glyph_dscs.append(f"    {{.bitmap_index = 0, .adv_w = {adv_w_fp}, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0}},")
            continue
        x0, y0, x1, y1 = fnt.getbbox(ch)
        w = max(1, x1 - x0)
        h = max(1, y1 - y0)
        canvas = Image.new("L", (w, h), 0)
        ImageDraw.Draw(canvas).text((-x0, -y0), ch, fill=255, font=fnt)
        ofs_x = x0
        ofs_y = ascent - y1
        max_top = max(max_top, ascent - y0)
        min_bot = min(min_bot, ofs_y)
        bmp_idx = len(bitmap_bytes)
        nibble_pair = 0
        has_high = False
        for a in canvas.getdata():
            nib = min(15, (a + 8) >> 4)
            if not has_high:
                nibble_pair = nib << 4
                has_high = True
            else:
                bitmap_bytes.append(nibble_pair | nib)
                has_high = False
        if has_high:
            bitmap_bytes.append(nibble_pair)
        glyph_dscs.append(
            f"    {{.bitmap_index = {bmp_idx}, .adv_w = {adv_w_fp}, .box_w = {w}, .box_h = {h}, .ofs_x = {ofs_x}, .ofs_y = {ofs_y}}},"
        )

    line_height = max_top - min_bot
    base_line = -min_bot
    ascii_pairs = [(i + 1, ord(ch)) for i, (ch, _) in enumerate(pairs) if ord(ch) < 0x100]
    cjk_pairs = [(i + 1, ord(ch)) for i, (ch, _) in enumerate(pairs) if ord(ch) >= 0x100]

    lines = [""]
    if extern_decl:
        lines.append(extern_decl)
    lines.append(f"static LV_ATTRIBUTE_LARGE_CONST const uint8_t {var_name}_bitmap[] = {{")
    for off in range(0, len(bitmap_bytes), 24):
        chunk = bitmap_bytes[off:off + 24]
        lines.append("    " + ",".join(f"0x{b:02x}" for b in chunk) + ",")
    lines.append("};")
    lines.append(f"static const lv_font_fmt_txt_glyph_dsc_t {var_name}_glyph_dsc[] = {{")
    lines.extend(glyph_dscs)
    lines.append("};")

    cmap_entries = []
    for tag, grp in (("asc", ascii_pairs), ("cjk", cjk_pairs)):
        if not grp:
            continue
        rs = grp[0][1]
        rl = grp[-1][1] - rs + 1
        gid0 = grp[0][0]
        ul_name = f"{var_name}_{tag}_ulist"
        lines.append(f"static const uint16_t {ul_name}[] = {{ " + ", ".join(str(cp - rs) for _, cp in grp) + " };")
        cmap_entries.append(
            f"    {{ .range_start = {rs}, .range_length = {rl}, .glyph_id_start = {gid0}, "
            f".unicode_list = {ul_name}, .glyph_id_ofs_list = NULL, .list_length = {len(grp)}, "
            f".type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY }},"
        )
    lines.append(f"static const lv_font_fmt_txt_cmap_t {var_name}_cmaps[] = {{")
    lines.extend(cmap_entries)
    lines.append("};")
    lines.append(f"static const lv_font_fmt_txt_dsc_t {var_name}_dsc = {{")
    lines.append(f"    .glyph_bitmap = {var_name}_bitmap, .glyph_dsc = {var_name}_glyph_dsc,")
    lines.append(f"    .cmaps = {var_name}_cmaps, .kern_dsc = NULL, .kern_scale = 0,")
    lines.append(f"    .cmap_num = {len(cmap_entries)}, .bpp = 4, .kern_classes = 0, .bitmap_format = 0,")
    lines.append("};")
    lines.append(f"const lv_font_t {var_name} = {{")
    lines.append("    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,")
    lines.append("    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,")
    lines.append(f"    .line_height = {line_height}, .base_line = {base_line},")
    lines.append("#if LV_VERSION_CHECK(9, 6, 0) || LVGL_VERSION_MAJOR >= 10")
    lines.append(f"    .cap_height = {cap_ascent}, .x_height = {int(cap_ascent * 0.72)},")
    lines.append("#endif")
    lines.append("    .subpx = LV_FONT_SUBPX_NONE, .underline_position = -2, .underline_thickness = 1,")
    lines.append("#if LV_VERSION_CHECK(9, 3, 0)")
    lines.append("    .static_bitmap = 1,")
    lines.append("#endif")
    lines.append(f"    .dsc = &{var_name}_dsc, .fallback = {fallback_expr}, .user_data = NULL,")
    lines.append("};")
    lines.append("")
    return lines


if __name__ == "__main__":
    if "--icons-only" in sys.argv[1:]:
        render_icons()
    else:
        generate_wallpaper_rgb565()
        render_icons()
        generate_thin_clock_font()
