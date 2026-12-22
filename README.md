# lowpoly-cpp

Turns a photo into a low-poly image, keeping as much detail as it can with as
few polygons as it can.

| | |
|---|---|
| ![](docs/img/monarch/raw.png) | ![](docs/img/monarch/final.png) |
| ![](docs/img/flower/raw.png) | ![](docs/img/flower/final.png) |
| ![](docs/img/canny-flower/raw.png) | ![](docs/img/canny-flower/final.png) |

This is a rewrite of an old class project (`fileMaker.cpp` and `driver.c`).
It is C++17 with two vendored stb headers, and runs on macOS, Linux and
Windows. There is an optional Metal backend on macOS and CUDA backend on
Linux and Windows.

```
lowpoly.h     types, stage signatures, the Gpu interface
lowpoly.cpp   cpu pipeline, cli, png writer, stage dumps, bench, tests
fit.h         the slow mesh fit behind --polys and the slow .lpc encoder
fit.cpp       --polys
lpc.cpp       the .lpc format, encoder and decoder
raster.h      polygon fill shared by the two
metal.mm      Metal kernels (compiled at startup) and ImageIO decode/encode
cuda.cu       the same kernels for CUDA
```

## 1. What it does

```sh
make                # macOS, cpu and Metal
make GPU=0          # cpu only, any platform
make CUDA=1         # Linux or Windows with nvcc
make test

cmake -B build && cmake --build build --config Release   # Visual Studio, or anywhere

./lowpoly photo.jpg                                  # photo-lowpoly.png
./lowpoly photo.jpg --points 2500                    # fewer, bigger polygons
./lowpoly photo.jpg --polys 2500                     # at most 2500 polygons, slower, more detail
./lowpoly photo.heic -o out.png -o out.svg           # raster and vector
./lowpoly photo.jpg --scale 3 --aa 3 -o print.png    # 3x size, antialiased
./lowpoly photo.jpg --stages out                     # also the stage images
./lowpoly photo.jpg --size 8000 -o out.lpc           # smallest files, see section 5
./lowpoly photo.jpg --size 8000 --effort 16 -o out.lpc   # slower, keeps more detail
./lowpoly photo.jpg --size 8000 --fill smooth -o out.lpc # colour slopes in the polygons
./lowpoly out.lpc -o out.png                         # and back
```

Input is anything stb_image reads, and on macOS anything ImageIO reads (heic,
webp, tiff, avif). Phone photos are turned upright. Output is png, jpg, bmp,
tga, ppm, svg or lpc, plus heic and tiff on macOS. Paths can be any Unicode.

## 2. How it works

Shown on `examples/monarch.jpg` at 2500 points.

**Edges.** Canny edge detection, all in integer math.

![](docs/img/monarch/edges.png)

**Points.** 5% of the points are scattered by edge density. The other 95% are
added in rounds. Each round builds the mesh, finds the polygons whose flat
colour is furthest from the photo, and splits them at the centre of their
worst pixels. The four corners are always points, and every point whose cell
touches a side gets a point on that side.

![](docs/img/monarch/points.png)

**Voronoi.** Every pixel is labelled with its nearest point. The search runs
per 8x8 tile over a short list of candidates, with SIMD.

![](docs/img/monarch/voronoi.png)

**Mesh.** Where three cells meet, their points form a triangle (blue), and
where four meet, a quad (orange). This is the Delaunay triangulation. Missing
triangles along the border and overlaps between near-cocircular points are
fixed exactly, so the mesh always covers the image with no gaps or overlaps.

Then the mesh is reshaped to fit the photo.

- An edge between two triangles is flipped to the other diagonal when that
  lowers the colour error.
- Each point is nudged a pixel or two when that lowers the error of the
  polygons around it.
- Neighbouring triangles with close colours are joined into one quad.

![](docs/img/monarch/polygons.png)

**Final.** Each polygon is filled with the mean colour of its pixels. Every
pixel belongs to exactly one polygon.

![](docs/img/monarch/final.png)

## 3. Options

```
lowpoly <input> [options]
  -o FILE            output, repeatable. png jpg bmp tga ppm svg lpc, heic tiff on macos
                     (default <input>-lowpoly.png)
  --scale F          output size multiplier, 0.01 to 100 (1)
  --aa N             supersample N x N then average down, 1 to 8 (1)
  --points N         interior sample points (10000)
  --polys N          fit at most N polygons, slower, keeps more detail than --points
  --effort N         rounds for --polys, above 8 also a slower fit for .lpc, 0 to 100 (8)
  --size BYTES       best .lpc output that fits, instead of --points
  --fill MODE        flat | smooth, colour slopes inside the triangles of a .lpc (flat)
  --levels N         grid levels for density weighting (150)
  --uniform F        fraction of points spread uniformly (0.08)
  --refine F         fraction of points placed by error refinement (0.95)
  --flip MODE        on | off, flip edges to lower the colour error (on)
  --relax N          rounds of nudging points to lower the colour error (2)
  --merge F          join close-coloured triangles into quads, 0 keeps them all (1)
  --seed N           rng seed (24301)
  --canny-low F      canny low threshold (5)
  --canny-high F     canny high threshold (25)
  --auto-canny       thresholds from the gradient distribution
  --color MODE       mean | corner (mean)
  --voronoi MODE     grid | jfa | brute (grid)
  --canny MODE       int | float (int)
  --extract MODE     hash | sort (hash)
  --raster MODE      bbox | owner (bbox)
  --backend MODE     auto | cpu | gpu (auto)
  --threads N        worker threads (all cores)
  --stages DIR       also write the six stage images to DIR
  --hull             overlay the seed hull on the output
  --text FILE        also write the Tri/Qua shape list
  --bench            time each stage against its alternatives
  -q                 quiet
```

`--relax 0` is about twice as fast for about 2 dB less detail.
`--refine 0 --flip off --relax 0 --merge 0` is the plain pipeline.

`--polys N` replaces the points, Voronoi and mesh steps with a slower fit. It
starts from one rectangle and splits it where a new point removes the most
error. Then each round moves the points, takes out up to half of the polygons
that matter least, and splits again where it helps most. Triangles and quads
are chosen together, and thin corners cost extra. It ignores `--points`,
`--refine`, `--flip`, `--relax` and `--merge`. `--effort 1` keeps about 60%
of the gain in 40% of the time.

## 4. Results

PSNR against the photo (higher keeps more detail), polygon count, and
pipeline time on an M5 Pro. The README images use `--points 2500 --uniform
0.02 --canny-low 20 --canny-high 60`, and 40/120 for the butterfly.

| image | points | plain pipeline | default |
|---|---|---|---|
| canny-flower 717x706 | 2500 | 23.7 dB, 4,767 polys, 4 ms | 35.6 dB, 3,682 polys, 37 ms |
| | 10000 | 28.7 dB, 18,398 polys, 6 ms | 39.2 dB, 14,611 polys, 66 ms |
| flower 1024x699 | 2500 | 22.8 dB, 4,812 polys, 5 ms | 34.3 dB, 3,506 polys, 42 ms |
| | 10000 | 27.8 dB, 18,619 polys, 7 ms | 37.8 dB, 13,855 polys, 74 ms |
| monarch 1300x975 | 2500 | 20.2 dB, 4,911 polys, 7 ms | 27.8 dB, 3,442 polys, 47 ms |
| | 10000 | 23.5 dB, 19,226 polys, 8 ms | 32.0 dB, 13,943 polys, 84 ms |
| moto-butterfly 1600x2844 | 2500 | 19.8 dB, 4,954 polys, 15 ms | 27.9 dB, 3,407 polys, 92 ms |
| | 10000 | 22.2 dB, 19,362 polys, 17 ms | 31.6 dB, 13,794 polys, 150 ms |

The default at 2500 points keeps more detail than the plain pipeline at 10000
points, with about a fifth of the polygons.

`--polys` against the default at the same number of polygons, as the mean of
the 18 Kodak images not used for tuning and of the four examples. Triangles
counts each quad as two. SSIM and MS-SSIM are on luma.

| images | polygons | triangles | PSNR | SSIM | MS-SSIM |
|---|---|---|---|---|---|
| Kodak | 497 | 764 -> 896 | 23.6 -> 24.6 | 0.580 -> 0.610 | 0.752 -> 0.800 |
| | 995 | 1,523 -> 1,788 | 24.8 -> 25.8 | 0.618 -> 0.653 | 0.811 -> 0.849 |
| | 3,487 | 5,257 -> 6,098 | 27.2 -> 28.4 | 0.707 -> 0.747 | 0.897 -> 0.919 |
| | 13,941 | 20,064 -> 22,518 | 30.4 -> 32.4 | 0.823 -> 0.865 | 0.958 -> 0.970 |
| examples | 497 | 742 -> 862 | 25.4 -> 26.7 | 0.801 -> 0.818 | 0.819 -> 0.861 |
| | 994 | 1,462 -> 1,708 | 27.5 -> 28.8 | 0.827 -> 0.841 | 0.871 -> 0.900 |
| | 3,487 | 5,072 -> 6,032 | 31.4 -> 32.5 | 0.873 -> 0.887 | 0.936 -> 0.952 |
| | 13,949 | 19,960 -> 23,657 | 35.2 -> 36.6 | 0.918 -> 0.929 | 0.973 -> 0.978 |

Part of this comes from using more quads. With the number of triangles held
equal instead, the Kodak gain is 0.7, 0.6, 0.8 and 1.5 dB. The other way round,
it reaches the PSNR of the default with about 40% fewer polygons at 1000 and
3500.

On 6 threads of a busy M5 Pro, best of three, kodim05 takes 1.8 s at 1000
polygons and 9.9 s at 14000. The 1600x2844 butterfly takes 5.4 s and 16.6 s.

The GPU backends are checked against the CPU bit for bit in `make test`, but
`--backend auto` stays on the CPU, which is faster end to end.

### Examples

Source on the left, output on the right. All stage images are in
`docs/img/<name>/`. Regenerate them with `make readme-images`.

| | |
|---|---|
| `canny-flower.jpg` (projectpro.io Canny recipe) | |
| ![](docs/img/canny-flower/raw.png) | ![](docs/img/canny-flower/final.png) |
| `flower.jpg` (Connelly Barnes, intro vision proj1) | |
| ![](docs/img/flower/raw.png) | ![](docs/img/flower/final.png) |
| `monarch.jpg` (NPS, Jamie Ratchford) | |
| ![](docs/img/monarch/raw.png) | ![](docs/img/monarch/final.png) |
| `moto-butterfly.jpg` (Unsplash, Motorola Edge 50 Fusion sample) | |
| ![](docs/img/moto-butterfly/raw.png) | ![](docs/img/moto-butterfly/final.png) |

## 5. As a compressor

An experiment: how small can the mesh get as a file, and does it beat JPEG?

A `.lpc` file holds the points and one colour per polygon. The decoder starts
from the Delaunay triangulation of the points, so most of the mesh does not have
to be stored. The file then lists the edges to flip and the triangle pairs to
join into quads. Points are a quadtree of occupied cells, and a point can stop
at a coarse cell when its exact place does not matter. Colours are predicted
from the neighbours already drawn and quantised more finely on big polygons.
Everything goes through an adaptive range coder that starts from typical
probabilities. The decoder uses only integers.

There are two fills. `--fill flat` is one colour per polygon and is the default.
`--fill smooth` gives every polygon a colour slope, and the decoder blurs the
result a little if that helped the encoder. It scores better but looks more like
a soft photo than a low-poly picture, mostly in the small files. Svg and
`--text` output of a smooth file is flat.

There are also two encoders. Up to `--effort 8` it is a fast fit without flips
or quads. Above 8, with `--size`, it uses the fit behind `--polys` with the real
price in bits of points, polygons and flips. Both weigh errors less in busy parts
of the photo, where they are harder to see.

The first version of the format had only flat triangles and no flips or quads.
Those files still decode to the same pixels. The tables are bytes of the first
version divided by bytes now at the same score, so 2 means half the size. They
are medians over six Kodak images and the four examples, at most 1000 pixels on
the long side. None of them were used for tuning.

PSNR is on RGB and the other four are on luma. GMSD compares edges and VIF
estimates how much of the detail is left.

Flat, `--effort 8`:

| bits per pixel | PSNR | SSIM | MS-SSIM | GMSD | VIF |
|---|---|---|---|---|---|
| 0.01 | 1.06 | 1.08 | 1.20 | 1.14 | 1.13 |
| 0.02 | 1.02 | 1.09 | 1.16 | 1.09 | 1.11 |
| 0.05 | 1.02 | 1.07 | 1.12 | 1.08 | 1.14 |
| 0.1 | 1.02 | 1.11 | 1.15 | 1.13 | 1.12 |
| 0.2 | 1.00 | 1.12 | 1.14 | 1.17 | 1.10 |
| 0.4 | 1.00 | 1.13 | 1.18 | 1.19 | 1.10 |

Flat, `--effort 40`:

| bits per pixel | PSNR | SSIM | MS-SSIM | GMSD | VIF |
|---|---|---|---|---|---|
| 0.01 | 1.20 | 1.39 | 1.42 | 1.21 | 1.55 |
| 0.02 | 1.22 | 1.48 | 1.49 | 1.22 | 1.63 |
| 0.05 | 1.26 | 1.58 | 1.62 | 1.28 | 1.79 |
| 0.1 | 1.21 | 1.54 | 1.59 | 1.46 | 1.63 |
| 0.2 | 1.33 | 1.53 | 1.45 | 1.40 | 1.57 |
| 0.4 | 1.27 | 1.54 | 1.44 | 1.40 | 1.50 |

Smooth, `--effort 8`:

| bits per pixel | PSNR | SSIM | MS-SSIM | GMSD | VIF |
|---|---|---|---|---|---|
| 0.01 | 1.06 | 1.41 | 1.30 | 2.65 | 1.56 |
| 0.02 | 1.03 | 1.43 | 1.35 | 2.31 | 1.51 |
| 0.05 | 1.16 | 1.76 | 1.47 | 1.94 | 1.70 |
| 0.1 | 1.23 | 1.66 | 1.43 | 1.81 | 1.69 |
| 0.2 | 1.20 | 1.59 | 1.50 | 1.68 | 1.64 |
| 0.4 | 1.17 | 1.53 | 1.45 | 1.53 | 1.52 |

Smooth, `--effort 40`:

| bits per pixel | PSNR | SSIM | MS-SSIM | GMSD | VIF |
|---|---|---|---|---|---|
| 0.01 | 1.30 | 1.97 | 1.65 | 3.05 | 2.15 |
| 0.02 | 1.45 | 2.11 | 1.92 | 2.73 | 2.31 |
| 0.05 | 1.53 | 2.25 | 1.88 | 2.38 | 2.39 |
| 0.1 | 1.62 | 2.09 | 1.82 | 2.15 | 2.33 |
| 0.2 | 1.54 | 1.97 | 1.81 | 1.91 | 2.12 |
| 0.4 | 1.47 | 1.86 | 1.69 | 1.79 | 1.84 |

The goal was 2 everywhere. Flat never gets there. Smooth at `--effort 40` gets
there in 12 of the 30 cells, on GMSD, VIF and SSIM at some sizes, and never on
PSNR or MS-SSIM. `--effort 16` gives most of the same gain in a third of the time.

The four examples are clean pictures and gain more than the Kodak ones. On six
more Kodak images that were not used for tuning either, smooth at `--effort 40`:

| bits per pixel | PSNR | SSIM | MS-SSIM | GMSD | VIF |
|---|---|---|---|---|---|
| 0.01 | 1.27 | 1.80 | 1.56 | 2.91 | 1.87 |
| 0.02 | 1.31 | 1.79 | 1.59 | 2.62 | 2.00 |
| 0.05 | 1.29 | 1.73 | 1.57 | 2.21 | 1.90 |
| 0.1 | 1.31 | 1.68 | 1.53 | 1.87 | 1.80 |
| 0.2 | 1.32 | 1.66 | 1.52 | 1.75 | 1.73 |
| 0.4 | 1.24 | 1.59 | 1.50 | 1.61 | 1.50 |

Not every photo gains on every score. At `--effort 40` the worst flat one is
kodim18 at 0.02, which needs 14% more bytes than before for the same GMSD. For
smooth at `--effort 8` it is kodim20 at 0.05, with 28% more for the same PSNR.

The next tables are JPEG bytes divided by `.lpc` bytes at the same score, so
above 1 means the `.lpc` is smaller. JPEG can shrink the photo to 75, 50, 35 or
25% before saving, and is scaled back up for scoring. The smallest one that
reaches the score counts.

Flat, `--effort 8`:

| bits per pixel | PSNR | SSIM | MS-SSIM | GMSD | VIF | smaller on all five |
|---|---|---|---|---|---|---|
| 0.01 | 2.92 | 2.86 | 2.35 | 1.80 | 2.14 | 10 of 10 |
| 0.02 | 2.25 | 2.08 | 1.63 | 0.98 | 1.47 | 4 of 10 |
| 0.05 | 1.86 | 1.46 | 1.20 | 0.65 | 1.02 | 1 of 10 |
| 0.1 | 1.78 | 1.18 | 1.02 | 0.70 | 0.85 | 1 of 10 |
| 0.2 | 1.57 | 1.01 | 0.85 | 0.63 | 0.75 | 0 of 10 |
| 0.4 | 1.37 | 0.87 | 0.72 | 0.62 | 0.74 | 0 of 10 |

Flat, `--effort 40`:

| bits per pixel | PSNR | SSIM | MS-SSIM | GMSD | VIF | smaller on all five |
|---|---|---|---|---|---|---|
| 0.01 | 3.25 | 3.38 | 2.62 | 1.83 | 2.45 | 10 of 10 |
| 0.02 | 2.56 | 2.60 | 1.89 | 1.05 | 1.93 | 5 of 10 |
| 0.05 | 2.41 | 1.90 | 1.52 | 0.78 | 1.51 | 3 of 10 |
| 0.1 | 2.16 | 1.54 | 1.21 | 0.86 | 1.21 | 2 of 10 |
| 0.2 | 1.83 | 1.26 | 0.97 | 0.80 | 1.06 | 1 of 10 |
| 0.4 | 1.54 | 1.04 | 0.85 | 0.69 | 0.98 | 0 of 10 |

Smooth, `--effort 40`:

| bits per pixel | PSNR | SSIM | MS-SSIM | GMSD | VIF | smaller on all five |
|---|---|---|---|---|---|---|
| 0.01 | 3.40 | 3.69 | 2.70 | 2.23 | 3.07 | 10 of 10 |
| 0.02 | 2.92 | 2.92 | 2.02 | 1.48 | 2.49 | 10 of 10 |
| 0.05 | 2.75 | 2.34 | 1.61 | 1.33 | 1.97 | 7 of 10 |
| 0.1 | 2.64 | 1.92 | 1.37 | 1.24 | 1.69 | 8 of 10 |
| 0.2 | 2.23 | 1.50 | 1.14 | 1.02 | 1.43 | 4 of 10 |
| 0.4 | 1.78 | 1.27 | 0.98 | 0.87 | 1.23 | 1 of 10 |

Per photo for smooth at `--effort 40`, using whichever score JPEG does best on:

| image | 0.01 | 0.02 | 0.05 | 0.1 | 0.2 | 0.4 |
|---|---|---|---|---|---|---|
| kodim04 | 2.64 | 1.59 | 1.30 | 1.08 | 0.93 | 0.79 |
| kodim05 | 2.18 | 1.26 | 0.90 | 0.96 | 0.94 | 0.87 |
| kodim08 | 2.32 | 1.20 | 0.94 | 1.16 | 0.98 | 0.86 |
| kodim15 | 3.89 | 3.20 | 2.12 | 1.57 | 1.19 | 0.88 |
| kodim19 | 1.89 | 1.37 | 1.36 | 0.98 | 0.96 | 0.90 |
| kodim24 | 2.03 | 1.22 | 0.90 | 1.02 | 0.88 | 0.75 |
| canny-flower | 3.17 | 2.71 | 2.28 | 1.87 | 1.46 | 1.06 |
| flower | 2.28 | 1.78 | 1.21 | 1.30 | 1.11 | 0.83 |
| monarch | 1.74 | 1.72 | 1.62 | 1.23 | 0.98 | 0.76 |
| moto-butterfly | 1.98 | 1.35 | 1.42 | 1.23 | 1.00 | 0.76 |

So flat still only beats JPEG on every score for really tiny files. Smooth with
the slow encoder does it for every photo up to 0.02 bits per pixel, which is about
2 KB for a 1000x750 photo, and for most of them at 0.1.

Encode and decode time for a 1000x750 photo on one thread of a busy M5 Pro:

| bits per pixel | first version | flat, 8 | smooth, 8 | flat, 16 | smooth, 16 | flat, 40 | smooth, 40 |
|---|---|---|---|---|---|---|---|
| 0.01 | 0.11 s, 5 ms | 0.21 s, 5 ms | 0.32 s, 9 ms | 0.8 s, 5 ms | 0.9 s, 9 ms | 2.2 s, 5 ms | 2.0 s, 9 ms |
| 0.05 | 0.34 s, 6 ms | 0.63 s, 7 ms | 0.69 s, 11 ms | 1.9 s, 7 ms | 2.2 s, 12 ms | 6.6 s, 7 ms | 6.9 s, 12 ms |
| 0.1 | 0.63 s, 8 ms | 1.0 s, 8 ms | 1.0 s, 15 ms | 3.6 s, 9 ms | 3.8 s, 15 ms | 11 s, 11 ms | 11 s, 16 ms |
| 0.2 | 0.79 s, 13 ms | 1.1 s, 13 ms | 1.8 s, 21 ms | 6.9 s, 15 ms | 6.2 s, 23 ms | 20 s, 15 ms | 17 s, 21 ms |
| 0.4 | 0.97 s, 17 ms | 1.1 s, 19 ms | 1.9 s, 28 ms | 11 s, 29 ms | 9.8 s, 35 ms | 33 s, 23 ms | 29 s, 46 ms |

Running JPEG on the polygon bytes themselves does not work. With the first
version on kodim08 at 3000 points, quality 75 cuts the 18 KB of colours to
9.3 KB, where the range coder needs 3.2 KB. On the whole list it moves the
corners by about 1000 pixels.

The constants and the starting probabilities come from 12 other Kodak images.
The example photos were JPEGs to begin with. The encoder uses floating point, so
two machines can write slightly different files.

`scripts/gain.py` makes the tables above for any images and takes `--effort`.
It builds the first version from git to compare with and also prints every
photo. `scripts/jpeg.py` is only the JPEG part. Both need numpy, scipy and pillow.

`scripts/lpc.py` compares against full size JPEG and WebP for any images, so its
JPEG numbers are worse than the ones above. It needs numpy, scipy, pillow, cjpeg
and ImageMagick.
