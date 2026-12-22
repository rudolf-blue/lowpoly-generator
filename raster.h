#pragma once
#include "lowpoly.h"

#include <algorithm>

// > 0 if d inside circumcircle of ccw a, b, c (exact for coords < 2^14)
static inline int64_t incircle(Pt a, Pt b, Pt c, Pt d) {
    int64_t ax = a.x - d.x, ay = a.y - d.y, bx = b.x - d.x, by = b.y - d.y, cx = c.x - d.x, cy = c.y - d.y;
    return (ax * ax + ay * ay) * (bx * cy - cx * by) - (bx * bx + by * by) * (ax * cy - cx * ay) +
           (cx * cx + cy * cy) * (ax * by - bx * ay);
}

struct Edges { int32_t a[4], b[4], c[4]; int n; int x0, y0, x1, y1, w, h; };

// edge functions are >= 0 inside for ccw vertices; terms stay under 2^30 for coords < 16384
static inline Edges edges_of(const Polygon& q, int w, int h) {
    Edges e; e.n = q.n;
    e.x0 = e.y0 = INT32_MAX; e.x1 = e.y1 = INT32_MIN;
    for (int i = 0; i < q.n; i++) {
        Pt u = q.v[i], v = q.v[(i + 1) % q.n];
        e.a[i] = -(v.y - u.y); e.b[i] = v.x - u.x; e.c[i] = -(e.a[i] * u.x + e.b[i] * u.y);
        e.x0 = std::min(e.x0, u.x); e.y0 = std::min(e.y0, u.y); e.x1 = std::max(e.x1, u.x); e.y1 = std::max(e.y1, u.y);
    }
    e.x0 = std::max(e.x0, 0); e.y0 = std::max(e.y0, 0); e.x1 = std::min(e.x1 + 1, w); e.y1 = std::min(e.y1 + 1, h);
    e.w = w; e.h = h;
    return e;
}

static inline int32_t floor_div32(int32_t a, int32_t b) { int32_t q = a / b; return q - ((a % b != 0) && ((a < 0) != (b < 0))); }
static inline int64_t floor_div(int64_t a, int64_t b) { int64_t q = a / b; return q - ((a % b != 0) && ((a < 0) != (b < 0))); }

// convex polygon, row y -> span [xl, xr]
// fill rule samples at (x + e, y + e^2), inward on the last column and row
template <class F> static inline void spans(const Edges& e, int ylo, int yhi, F&& f) {
    int y0 = std::max(e.y0, ylo), y1 = std::min(e.y1, yhi);
    for (int y = y0; y < y1; y++) {
        int sy = y == e.h - 1 ? -1 : 1;
        // columns before the last, nudged right
        int64_t xl = e.x0, xr = std::min(e.x1, e.w - 1) - 1;
        for (int i = 0; i < e.n; i++) {
            // fits in 32 bits
            int32_t a = e.a[i], k = e.b[i] * y + e.c[i];
            if (a > 0) xl = std::max<int64_t>(xl, -floor_div32(k, a));            // a*x + k >= 0
            else if (a < 0) xr = std::min<int64_t>(xr, -floor_div32(-k, -a) - 1);  // x < k / -a
            else if (k < 0 || (k == 0 && e.b[i] * sy <= 0)) xr = xl - 1;
        }
        // the last column, nudged left
        bool last = e.x1 == e.w;
        for (int i = 0; i < e.n && last; i++) {
            int64_t v = (int64_t)e.a[i] * (e.w - 1) + (int64_t)e.b[i] * y + e.c[i];
            last = v > 0 || (v == 0 && (e.a[i] < 0 || (e.a[i] == 0 && e.b[i] * sy > 0)));
        }
        if (xl <= xr) f(y, (int)xl, last ? e.w - 1 : (int)xr);
        else if (last) f(y, e.w - 1, e.w - 1);
    }
}

template <class F> static inline void walk(const Edges& e, int w, int ylo, int yhi, F&& f) {
    spans(e, ylo, yhi, [&](int y, int xl, int xr) {
        size_t row = (size_t)y * w;
        for (int x = xl; x <= xr; x++) f(row + x);
    });
}

// per-row prefix sums of r, g, b, r^2 + g^2 + b^2
struct PolySums {
    uint64_t s[3] = {0, 0, 0}, s2 = 0, n = 0;
    double sse() const { return n ? s2 - ((double)s[0] * s[0] + (double)s[1] * s[1] + (double)s[2] * s[2]) / n : 0; }
};
struct RowSums {
    int w, h;
    size_t pw;
    std::vector<uint32_t> pre;
    explicit RowSums(const Image& src) : w(src.w), h(src.h), pw((size_t)src.w + 1), pre(pw * src.h * 4) {
        parallel_for(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; y++) {
                uint32_t* o = &pre[(size_t)y * pw * 4];
                const Rgb* row = &src.px[(size_t)y * w];
                o[0] = o[1] = o[2] = o[3] = 0;
                for (int x = 0; x < w; x++) {
                    Rgb p = row[x];
                    uint32_t* a = o + (size_t)x * 4;
                    a[4] = a[0] + p.r; a[5] = a[1] + p.g; a[6] = a[2] + p.b;
                    a[7] = a[3] + p.r * p.r + p.g * p.g + p.b * p.b;
                }
            }
        });
    }
    PolySums of(const Polygon& q) const {
        PolySums r;
        spans(edges_of(q, w, h), 0, h, [&](int y, int xl, int xr) {
            const uint32_t* a = &pre[((size_t)y * pw + xl) * 4];
            const uint32_t* b = &pre[((size_t)y * pw + xr + 1) * 4];
            r.s[0] += b[0] - a[0]; r.s[1] += b[1] - a[1]; r.s[2] += b[2] - a[2]; r.s2 += b[3] - a[3];
            r.n += xr - xl + 1;
        });
        return r;
    }
};
