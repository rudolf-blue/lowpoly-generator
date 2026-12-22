#!/usr/bin/env python3
# jpeg bytes over .lpc bytes at the same psnr and ssim and ms-ssim
import io, os, subprocess, sys, tempfile
from concurrent.futures import ProcessPoolExecutor

import numpy as np
from PIL import Image, ImageOps
from scipy.ndimage import gaussian_filter

from lpc import HERE, luma

BPP = [0.02, 0.05, 0.1, 0.2, 0.4]
SCALES = [1, 0.75, 0.5, 0.35, 0.25]
QUALITY = [1, 3, 5, 8, 12, 17, 25, 35, 50, 65, 80, 92]
WEIGHTS = [0.0448, 0.2856, 0.3001, 0.2363, 0.1333]


def blur(x):
    return gaussian_filter(x, 1.5, truncate=3.5)


def pyramid(a):
    out = []
    for _ in WEIGHTS:
        m = blur(a)
        out.append((a, m, blur(a * a) - m * m))
        h, w = a.shape[0] // 2 * 2, a.shape[1] // 2 * 2
        a = (a[:h:2, :w:2] + a[1:h:2, :w:2] + a[:h:2, 1:w:2] + a[1:h:2, 1:w:2]) / 4
    return out


def scores(ref, levels, img):
    x = np.asarray(img).astype("f4")
    psnr = 10 * np.log10(65025 / ((ref - x) ** 2).mean())
    ms = 1
    for k, ((a, ma, va), (b, mb, vb)) in enumerate(zip(levels, pyramid(luma(x).astype("f4")))):
        c = (2 * (blur(a * b) - ma * mb) + 58.5225) / (va + vb + 58.5225)
        full = c * (2 * ma * mb + 6.5025) / (ma * ma + mb * mb + 6.5025)
        if k == 0:
            ssim = full.mean()
        ms *= max(0, (full if k == 4 else c).mean()) ** WEIGHTS[k]
    return psnr, ssim, ms


def jpegs(im, ref, levels, scale):
    small = im if scale == 1 else im.resize((round(im.width * scale), round(im.height * scale)), Image.LANCZOS)
    out = []
    for q in QUALITY:
        b = io.BytesIO()
        small.save(b, "jpeg", quality=q, optimize=True, progressive=True)
        back = Image.open(b).convert("RGB")
        if scale != 1:
            back = back.resize(im.size, Image.BICUBIC)
        out.append((b.tell(), *scores(ref, levels, back)))
    return out


# smallest jpeg over all scales
def need(curves, k, want):
    sizes = []
    for c in curves:
        if c[0][k] >= want:
            sizes.append(c[0][0])
        for a, b in zip(c, c[1:]):
            if a[k] < want <= b[k]:
                sizes.append(a[0] * (b[0] / a[0]) ** ((want - a[k]) / (b[k] - a[k])))
                break
    return min(sizes, default=np.nan)


def measure(path):
    im = ImageOps.exif_transpose(Image.open(path)).convert("RGB")
    im.thumbnail((1000, 1000), Image.LANCZOS)
    ref = np.asarray(im).astype("f4")
    levels = pyramid(luma(ref).astype("f4"))
    curves = [jpegs(im, ref, levels, s) for s in SCALES]
    rows = []
    with tempfile.TemporaryDirectory() as tmp:
        ppm, lpc, out = f"{tmp}/ref.ppm", f"{tmp}/x.lpc", f"{tmp}/x.ppm"
        im.save(ppm)
        for bpp in BPP:
            size = int(bpp * im.width * im.height / 8)
            subprocess.run([f"{HERE}/lowpoly", ppm, "-q", "--threads", "1", "--size", str(size), "-o", lpc], check=True)
            subprocess.run([f"{HERE}/lowpoly", lpc, "-q", "-o", out], check=True)
            got = scores(ref, levels, Image.open(out))
            rows.append([need(curves, k + 1, got[k]) / os.path.getsize(lpc) for k in range(3)])
    return rows


def show(name, rows, form="{:.2f}"):
    print(f"| {name} | " + " | ".join(" / ".join(form.format(x) for x in r) for r in rows) + " |")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: jpeg.py image...")
    print("| image | " + " | ".join(map(str, BPP)) + " |")
    print("|" + "---|" * (len(BPP) + 1))
    with ProcessPoolExecutor(6) as ex:
        done = np.array(list(ex.map(measure, sys.argv[1:])))
    for path, rows in zip(sys.argv[1:], done):
        show(os.path.splitext(os.path.basename(path))[0], rows)
    show("median", np.nanmedian(done, 0))
    show("lpc smaller", (done > 1).sum(0), "{}")
