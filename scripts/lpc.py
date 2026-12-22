#!/usr/bin/env python3
# rate and quality of .lpc against cjpeg and webp
import io, os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BPP = [0.02, 0.05, 0.1, 0.2, 0.3, 0.4, 0.6, 0.8, 1.2, 1.6, 2]


def luma(a):
    return a @ np.array([0.299, 0.587, 0.114])


def ssim(a, b):
    f = lambda x: gaussian_filter(x, 1.5, truncate=3.5)
    ma, mb = f(a), f(b)
    va, vb, ab = f(a * a) - ma * ma, f(b * b) - mb * mb, f(a * b) - ma * mb
    c1, c2 = 6.5025, 58.5225
    s = (2 * ma * mb + c1) * (2 * ab + c2) / ((ma * ma + mb * mb + c1) * (va + vb + c2))
    return s[5:-5, 5:-5].mean()


def pixels(f):
    return np.asarray(Image.open(f).convert("RGB")).astype(float)


def score(ref, data):
    out = pixels(data)
    return 10 * np.log10(65025 / ((ref - out) ** 2).mean()), ssim(luma(ref), luma(out))


def lpc(ppm, ref, size, tmp):
    f = f"{tmp}/{size}.lpc"
    subprocess.run([f"{HERE}/lowpoly", ppm, "-q", "--threads", "1", "--size", str(size), "-o", f], check=True)
    subprocess.run([f"{HERE}/lowpoly", f, "-q", "-o", f + ".ppm"], check=True)
    return (os.path.getsize(f), *score(ref, f + ".ppm"))


def cjpeg(ppm, ref, q):
    b = subprocess.run(["cjpeg", "-quality", str(q), "-optimize", "-progressive", ppm], capture_output=True, check=True).stdout
    return (len(b), *score(ref, io.BytesIO(b)))


def webp(ppm, ref, q):
    b = io.BytesIO()
    Image.open(ppm).save(b, "webp", quality=q, method=6)
    return (b.tell(), *score(ref, b))


# bytes for the same score, None below the floor or above the range
def size_at(curve, k, want):
    curve = sorted(curve)
    if curve[0][k] >= want:
        return None
    for a, b in zip(curve, curve[1:]):
        if a[k] < want <= b[k]:
            t = (want - a[k]) / (b[k] - a[k])
            return a[0] * (b[0] / a[0]) ** t
    return None


def score_at(curve, k, size):
    curve = sorted(curve)
    if curve[0][0] > size:
        return None
    for a, b in zip(curve, curve[1:]):
        if a[0] <= size < b[0]:
            return a[k] + (b[k] - a[k]) * np.log(size / a[0]) / np.log(b[0] / a[0])
    return None


# bits per pixel where the other codec catches up
def even(ours, curve, k, n):
    last = None
    for x in ours:
        z = size_at(curve, k, x[k])
        if z is None:
            if x[k] > max(c[k] for c in curve):
                return None
            continue
        t = np.log(x[0] / z)
        if t >= 0:
            return x[0] * 8 / n if last is None else np.exp(last[0] + (np.log(x[0]) - last[0]) * last[1] / (last[1] - t)) * 8 / n
        last = np.log(x[0]), t
    return None


def measure(path, codecs, qs):
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor() as ex:
        ppm = f"{tmp}/ref.ppm"
        subprocess.run(["magick", path, "-auto-orient", ppm], check=True)
        ref = pixels(ppm)
        n = ref.shape[0] * ref.shape[1]
        ours = [ex.submit(lpc, ppm, ref, int(b * n / 8), tmp) for b in BPP if b * n < 2e6]
        rest = {c.__name__: [ex.submit(c, ppm, ref, q) for q in qs] for c in codecs}
        return n, [f.result() for f in ours], {k: [f.result() for f in v] for k, v in rest.items()}


def cell(v, form="{:.0f}"):
    return "-" if v is None else form.format(v)


if __name__ == "__main__":
    qs = [1, 2, 3, 4, 5, 6, 8, 10, 13, 16, 20, 25, 30, 40, 50, 60, 70, 80, 90]
    print("| image | bpp | bytes | raw / lpc | psnr | ssim | jpeg bytes, same psnr | same ssim | jpeg psnr, ssim at the same size | webp bytes, same psnr | same ssim |")
    print("|" + "---|" * 11)
    with ThreadPoolExecutor() as ex:
        done = list(ex.map(lambda path: measure(path, [cjpeg, webp], qs), sys.argv[1:]))
    for path, (n, ours, rest) in zip(sys.argv[1:], done):
        for size, p, s in ours:
            j, w = rest["cjpeg"], rest["webp"]
            print(f"| {os.path.basename(path)} | {size * 8 / n:.3f} | {size} | {n * 3 / size:.0f} | {p:.2f} | {s:.3f} | {cell(size_at(j, 1, p))} | {cell(size_at(j, 2, s))}"
                  f" | {cell(score_at(j, 1, size), '{:.2f}')}, {cell(score_at(j, 2, size), '{:.3f}')} | {cell(size_at(w, 1, p))} | {cell(size_at(w, 2, s))} |")
        name = os.path.basename(path)
        for c, curve in rest.items():
            print(f"{name}: {c} even at {cell(even(ours, curve, 1, n), '{:.2f}')} bpp by psnr, {cell(even(ours, curve, 2, n), '{:.2f}')} by ssim", file=sys.stderr)
