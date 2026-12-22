#!/usr/bin/env python3
# bytes of the first .lpc codec over bytes of this one at the same score
import argparse, io, json, os, subprocess, tarfile, tempfile
from concurrent.futures import ProcessPoolExecutor
from functools import partial

import numpy as np
from PIL import Image, ImageOps

from jpeg import BPP, NAMES, SCALES, jpegs, luma, need, pyramid, scores, table
from lpc import HERE

OLD = "0580a5a"
CURVE = sorted([0.0075 * 2 ** (i / 2) for i in range(19)] + BPP)
FILLS = ["flat", "smooth"]


def build(tmp):
    tar = subprocess.run(["git", "-C", HERE, "archive", OLD], capture_output=True, check=True).stdout
    tarfile.open(fileobj=io.BytesIO(tar)).extractall(tmp, filter="data")
    subprocess.run(["make", "-C", tmp, "GPU=0", "lowpoly"], capture_output=True, check=True)
    return f"{tmp}/lowpoly"


def code(tool, ppm, bpp, flags, score):
    w, h = Image.open(ppm).size
    with tempfile.TemporaryDirectory() as tmp:
        lpc, out = f"{tmp}/x.lpc", f"{tmp}/x.ppm"
        subprocess.run([tool, ppm, "-q", "--threads", "1", "--size", str(int(bpp * w * h / 8)), "-o", lpc, *flags], check=True)
        subprocess.run([tool, lpc, "-q", "-o", out], check=True)
        return (os.path.getsize(lpc), *score(Image.open(out)))


# bytes of the old codec and which side of its curve we fell off
def old_bytes(curve, k, want):
    curve = sorted(curve)
    if curve[0][k] >= want:
        return curve[0][0], "<"
    for a, b in zip(curve, curve[1:]):
        if a[k] < want <= b[k]:
            return a[0] * (b[0] / a[0]) ** ((want - a[k]) / (b[k] - a[k])), ""
    return curve[-1][0], ">"


def measure(tool, effort, path):
    im = ImageOps.exif_transpose(Image.open(path)).convert("RGB")
    im.thumbnail((1000, 1000), Image.LANCZOS)
    ref = np.asarray(im).astype("f4")
    levels = pyramid(luma(ref).astype("f4"))
    score = partial(scores, ref, levels)
    with tempfile.TemporaryDirectory() as tmp:
        ppm = f"{tmp}/ref.ppm"
        im.save(ppm)
        old = {b: code(tool, ppm, b, [], score) for b in CURVE}
        new = {f: [code(f"{HERE}/lowpoly", ppm, b, ["--fill", f, "--effort", str(effort)], score) for b in BPP] for f in FILLS}
    jpg = [jpegs(im, ref, levels, s) for s in SCALES]
    out = {}
    for f in FILLS:
        out[f] = [{
            "bytes": r[0],
            "score": r[1:],
            "gain": [r[k + 1] - old[b][k + 1] for k in range(5)],
            "ratio": [(lambda n, side: (n / r[0], side))(*old_bytes(old.values(), k + 1, r[k + 1])) for k in range(5)],
            "jpeg": [need(jpg, k + 1, r[k + 1]) / r[0] for k in range(5)],
        } for b, r in zip(BPP, new[f])]
    return out


def median(cells):
    c = sorted(cells)
    mid = {c[(len(c) - 1) // 2], c[len(c) // 2]}
    return f"{np.median([v for v, _ in c]):.2f}" + "".join(sorted({s for _, s in mid}))


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("images", nargs="+")
    ap.add_argument("--effort", type=int, default=8)
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--json")
    a = ap.parse_args()
    with tempfile.TemporaryDirectory() as tmp, ProcessPoolExecutor(a.jobs) as ex:
        done = list(ex.map(partial(measure, build(tmp), a.effort), a.images))
    names = [os.path.splitext(os.path.basename(p))[0] for p in a.images]
    if a.json:
        json.dump(dict(zip(names, done)), open(a.json, "w"), default=float)
    for f in FILLS:
        rows = lambda key: [[[d[f][i][key][k] for d in done] for k in range(5)] for i in range(len(BPP))]
        ratio = rows("ratio")
        print(f"## {f}\n\nold bytes / new bytes, median\n")
        table(["bits per pixel", *NAMES], [[str(b), *map(median, r)] for b, r in zip(BPP, ratio)])
        print("worst photo\n")
        worst = lambda c: "{:.2f} {}".format(*min((v, n) for (v, _), n in zip(c, names)))
        table(["bits per pixel", *NAMES], [[str(b), *map(worst, r)] for b, r in zip(BPP, ratio)])
        print("score gained at the same bytes, median\n")
        table(["bits per pixel", *NAMES], [[str(b), *(f"{np.median(c):+.{2 if k == 0 else 3}f}" for k, c in enumerate(r))] for b, r in zip(BPP, rows("gain"))])
        print("jpeg bytes / new bytes, median\n")
        table(["bits per pixel", *NAMES], [[str(b), *(f"{np.nanmedian(c):.2f}" for c in r)] for b, r in zip(BPP, rows("jpeg"))])
        print("per photo, old bytes / new bytes for PSNR SSIM MS-SSIM GMSD VIF\n")
        table(["image", *map(str, BPP)], [[n, *(" ".join("{:.2f}{}".format(*c) for c in cell["ratio"]) for cell in d[f])] for n, d in zip(names, done)])
