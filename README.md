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
fit.cpp       the slow mesh fit behind --polys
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
  --effort N         rounds for --polys, 0 to 100 (8)
  --size BYTES       best .lpc output that fits, instead of --points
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

A `.lpc` file holds the points and one colour per triangle. The mesh is the
Delaunay triangulation of the points, so the decoder rebuilds it and no
indices are stored. Points are a quadtree of occupied cells. Colours are
predicted from the neighbours already drawn, quantised more finely on big
triangles, and both go through an adaptive range coder. The decoder uses only
integers.

The encoder has its own mesh fitting and reads only `--points` or `--size`.
Flips and quads are left out. Sending flips saved about 2%.

Bytes for the same picture, Kodak image 4 at 3000 points. The Huffman size is
counted, there is no coder for it:

| polygon list | shared vertices | points only | Huffman | range coder |
|---|---|---|---|---|
| 89,790 | 52,030 | 25,083 | 8,225 | 7,426 |

About 40% of the file is points and 60% is colours.

The table is JPEG bytes divided by `.lpc` bytes at the same score, so above 1
means the `.lpc` is smaller. PSNR is on RGB and the other four are on luma. GMSD
compares edges and VIF estimates how much of the detail is left. JPEG can shrink
the photo to 75, 50, 35 or 25% before saving, and is scaled back up for scoring.
The smallest one that reaches the score counts. Photos are at most 1000 pixels
on the long side. These are medians over six Kodak images and the four examples.

| bits per pixel | PSNR | SSIM | MS-SSIM | GMSD | VIF | smaller on all five |
|---|---|---|---|---|---|---|
| 0.01 | 2.81 | 2.75 | 2.23 | 1.77 | 2.06 | 10 of 10 |
| 0.02 | 2.16 | 2.03 | 1.52 | 0.97 | 1.39 | 4 of 10 |
| 0.05 | 1.82 | 1.43 | 1.12 | 0.63 | 0.94 | 1 of 10 |
| 0.1 | 1.75 | 1.11 | 0.91 | 0.65 | 0.77 | 1 of 10 |
| 0.2 | 1.59 | 0.95 | 0.76 | 0.57 | 0.70 | 0 of 10 |
| 0.4 | 1.37 | 0.78 | 0.64 | 0.54 | 0.66 | 0 of 10 |

Per photo, using whichever score JPEG does best on:

| image | 0.01 | 0.02 | 0.05 | 0.1 | 0.2 | 0.4 |
|---|---|---|---|---|---|---|
| kodim04 | 1.79 | 1.10 | 0.79 | 0.71 | 0.64 | 0.58 |
| kodim05 | 1.97 | 0.99 | 0.45 | 0.33 | 0.46 | 0.54 |
| kodim08 | 2.30 | 1.15 | 0.46 | 0.34 | 0.48 | 0.53 |
| kodim15 | 2.54 | 1.85 | 1.22 | 1.00 | 0.77 | 0.65 |
| kodim19 | 1.76 | 0.94 | 0.65 | 0.59 | 0.48 | 0.50 |
| kodim24 | 1.73 | 0.92 | 0.47 | 0.36 | 0.43 | 0.46 |
| canny-flower | 1.97 | 1.32 | 0.89 | 0.68 | 0.59 | 0.55 |
| flower | 1.48 | 0.91 | 0.52 | 0.41 | 0.37 | 0.33 |
| monarch | 1.30 | 0.82 | 0.85 | 0.73 | 0.60 | 0.52 |
| moto-butterfly | 1.53 | 0.88 | 0.61 | 0.63 | 0.50 | 0.39 |

So it only beats JPEG for really tiny files, around 1 KB for a 1000x750 photo.
At 2 KB it depends on the photo and the score. PSNR likes it the most and GMSD
the least. An older version of this table only had PSNR and SSIM against full
size JPEGs, which made JPEG look a lot worse than it is.

WebP was only tested at full size. It passes `.lpc` at about 0.1 to 0.4 bits
per pixel by PSNR.

Running JPEG on the polygon bytes themselves does not work. On kodim08 at
3000 points, quality 75 cuts the 18 KB of colours to 9.3 KB, where the range
coder needs 3.2 KB. On the whole list it moves the corners by about 1000
pixels.

The codec's constants were tuned on six other Kodak images. The example photos
were JPEGs to begin with.

`scripts/jpeg.py` makes the two tables above for any images. It needs numpy, scipy
and pillow.

`scripts/lpc.py` compares against full size JPEG and WebP for any images, so its
JPEG numbers are worse than the ones above. It needs numpy, scipy, pillow, cjpeg
and ImageMagick.
