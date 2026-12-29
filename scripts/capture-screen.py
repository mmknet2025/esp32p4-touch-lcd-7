#!/usr/bin/env python3
import argparse
import os
import re
import urllib.parse
import urllib.request
from PIL import Image

try:
    import numpy as np
except ImportError:
    np = None
    from array import array

# 默认输出到当前目录：原先 3 个默认路径硬编码到其它工具的 scratch 目录（~/.gemini/...），
# 换机器或清理那次会话后脚本直接失败。串口日志路径改为可选（P4_SERIAL_LOG）。
DEFAULT_LOG = os.environ.get("P4_SERIAL_LOG", "")
DEFAULT_OUT = "screen.png"
DEFAULT_CROP = "screen_topright.png"
DEFAULT_TOKEN = "p4tablet-fb"


def ensure_parent(path: str) -> None:
    """输出到当前目录时 dirname 为空，makedirs('') 会抛错；这里显式跳过。"""
    parent = os.path.dirname(path)
    if parent:
        os.makedirs(parent, exist_ok=True)


def detect_ip(log_path: str) -> str:
    if os.path.exists(log_path):
        with open(log_path, "rb") as f:
            text = f.read().decode("utf-8", errors="replace")
        matches = re.findall(r"sta ip:\s*([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+)", text)
        if matches:
            return matches[-1]
    return "192.168.5.49"


def main():
    parser = argparse.ArgumentParser(description="Capture ESP32-P4 framebuffer over HTTP")
    parser.add_argument("ip", nargs="?", default=None, help="Board IP (optional)")
    parser.add_argument("out_png", nargs="?", default=DEFAULT_OUT, help="Output PNG path")
    parser.add_argument("--crop-out", default=DEFAULT_CROP, help="Top-right 2x crop PNG path")
    parser.add_argument("--token", default=os.environ.get("P4_FB_TOKEN", DEFAULT_TOKEN),
                        help="fb_server token (must match firmware FB_SERVER_TOKEN)")
    args = parser.parse_args()

    ip = args.ip or detect_ip(DEFAULT_LOG)
    url = f"http://{ip}:8080/fb.raw?token={urllib.parse.quote(args.token, safe='')}"
    print(f"Fetching {url} ...")
    req = urllib.request.Request(url, headers={"X-FB-Token": args.token})
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with opener.open(req, timeout=20) as resp:
        w = int(resp.headers.get("X-Width", "720"))
        h = int(resp.headers.get("X-Height", "1280"))
        bpp = int(resp.headers.get("X-Bpp", "16"))
        rot = int(resp.headers.get("X-Rotation", "270"))
        raw = resp.read()

    expected = w * h * (bpp // 8)
    if len(raw) != expected:
        raise RuntimeError(f"Expected {expected} bytes, got {len(raw)}")

    if bpp != 16:
        raise RuntimeError(f"Unsupported bpp={bpp}")

    if np is not None:
        px = np.frombuffer(raw, dtype="<u2").reshape((h, w))
        r = (((px >> 11) & 0x1F).astype(np.uint16) * 255 // 31).astype(np.uint8)
        g = (((px >> 5) & 0x3F).astype(np.uint16) * 255 // 63).astype(np.uint8)
        b = ((px & 0x1F).astype(np.uint16) * 255 // 31).astype(np.uint8)
        rgb = np.stack([r, g, b], axis=-1)
        mean_rgb = rgb.mean(axis=(0, 1))
        img = Image.fromarray(rgb, mode="RGB")
    else:
        arr = array("H")
        arr.frombytes(raw)
        buf = bytearray(w * h * 3)
        sum_r = sum_g = sum_b = 0
        for i, v in enumerate(arr):
            rv = ((v >> 11) & 0x1F) * 255 // 31
            gv = ((v >> 5) & 0x3F) * 255 // 63
            bv = (v & 0x1F) * 255 // 31
            j = i * 3
            buf[j] = rv
            buf[j + 1] = gv
            buf[j + 2] = bv
            sum_r += rv
            sum_g += gv
            sum_b += bv
        n = w * h
        mean_rgb = (sum_r / n, sum_g / n, sum_b / n)
        img = Image.frombytes("RGB", (w, h), bytes(buf))

    if rot == 270:
        img = img.transpose(Image.Transpose.ROTATE_270)
    elif rot == 90:
        img = img.transpose(Image.Transpose.ROTATE_90)
    elif rot == 180:
        img = img.transpose(Image.Transpose.ROTATE_180)

    ensure_parent(args.out_png)
    img.save(args.out_png)

    crop = img.crop((800, 0, 1280, 260))
    crop_2x = crop.resize((crop.width * 2, crop.height * 2), Image.Resampling.LANCZOS)
    ensure_parent(args.crop_out)
    crop_2x.save(args.crop_out)

    print(f"Saved full: {args.out_png} ({img.width}x{img.height})")
    print(f"Saved crop: {args.crop_out} ({crop_2x.width}x{crop_2x.height})")
    print(f"Mean RGB: R={mean_rgb[0]:.1f}, G={mean_rgb[1]:.1f}, B={mean_rgb[2]:.1f}")


if __name__ == "__main__":
    main()
