#include "fit.h"

#include <array>
#include <cmath>
#include <cstring>
#include <queue>

#include "third_party/stb_image.h"
#include "third_party/stb_image_write.h"

using std::vector;

static double K(const char* n, double d) { const char* s = getenv(n); return s ? atof(s) : d; }
namespace {
constexpr uint32_t NONE = UINT32_MAX;

struct Tuning { double chroma, mask, soft, point, prune, step, lam; };
constexpr Tuning FLAT = {1, 0.17, 42, 0.022, 0.39, 0.25, 0.07}, SMOOTH = {0.7, 0.34, 100, 0.011, 0.3, 0.2, 0.07};

// weighted sums over a triangle of a plane fit
struct Sums {
    double n = 0, w = 0, x = 0, y = 0, xx = 0, xy = 0, yy = 0, e = 0, c[3] = {}, cx[3] = {}, cy[3] = {};
    // error of the plane v + gx x + gy y without the constant part
    double err(int j, double v, double gx, double gy) const {
        return w * v * v + gx * gx * xx + gy * gy * yy + 2 * (v * gx * x + v * gy * y + gx * gy * xy) - 2 * (v * c[j] + gx * cx[j] + gy * cy[j]);
    }
    // best slope and how much error it removes
    double slope(int j, double& gx, double& gy) const {
        double a = cx[j] - x * c[j] / w, b = cy[j] - y * c[j] / w, tiny = 0.02 * w;
        double sxx = xx - x * x / w + tiny, sxy = xy - x * y / w, syy = yy - y * y / w + tiny, det = sxx * syy - sxy * sxy;
        gx = (a * syy - b * sxy) / det;
        gy = (b * sxx - a * sxy) / det;
        return gx * a + gy * b;
    }
};

// luma and two chroma planes with row sums for fitting
struct Field {
    int w, h, k;
    bool smooth;
    Tuning tune;
    double wt[3], lam = 0;
    vector<float> px, mask;
    vector<double> pre;

    Field(const Image& a, bool smooth) : w(a.w), h(a.h), k(smooth ? 10 : 5), smooth(smooth), tune(smooth ? SMOOTH : FLAT),
        wt{3, 0.5 * tune.chroma, 0.75 * tune.chroma}, px(a.size() * 3), mask(a.size()), pre(((size_t)a.w + 1) * a.h * k) {
        for (size_t i = 0; i < a.size(); i++) {
            int r = a.px[i].r, g = a.px[i].g, b = a.px[i].b;
            px[3 * i] = (r + 2 * g + b) / 4.f; px[3 * i + 1] = (float)(r - b); px[3 * i + 2] = (2 * g - r - b) / 2.f;
        }
        weigh();
        for (int y = 0; y < h; y++) {
            double* o = &pre[((size_t)w + 1) * y * k];
            for (int x = 0; x < w; x++, o += k) {
                size_t i = (size_t)y * w + x;
                double q = mask[i], c[3] = {px[3 * i], px[3 * i + 1], px[3 * i + 2]};
                double v[10] = {q, q * c[0], q * c[1], q * c[2], q * (wt[0] * c[0] * c[0] + wt[1] * c[1] * c[1] + wt[2] * c[2] * c[2]),
                                q * x, q * x * x, q * c[0] * x, q * c[1] * x, q * c[2] * x};
                for (int j = 0; j < k; j++) o[k + j] = o[j] + v[j];
            }
        }
    }
    // errors show less where the photo is busy
    void weigh() {
        constexpr int R = 4;
        vector<double> col((size_t)w * 2);
        double sum = 0;
        for (int y = 0; y < h; y++) {
            auto add = [&](int row, double z) { for (int x = 0; x < w; x++) { double v = px[((size_t)row * w + x) * 3]; col[2 * x] += z * v; col[2 * x + 1] += z * v * v; } };
            if (!y) for (int i = 0; i < std::min(R, h); i++) add(i, 1);
            if (y + R < h) add(y + R, 1);
            if (y > R) add(y - R - 1, -1);
            int rows = std::min(h, y + R + 1) - std::max(0, y - R);
            double a = 0, b = 0;
            for (int x = 0; x < std::min(R, w); x++) { a += col[2 * x]; b += col[2 * x + 1]; }
            for (int x = 0; x < w; x++) {
                if (x + R < w) { a += col[2 * (x + R)]; b += col[2 * (x + R) + 1]; }
                if (x > R) { a -= col[2 * (x - R - 1)]; b -= col[2 * (x - R - 1) + 1]; }
                double n = (double)rows * (std::min(w, x + R + 1) - std::max(0, x - R)), var = std::max(0., b / n - a / n * (a / n));
                sum += mask[(size_t)y * w + x] = (float)std::pow(1 + var / tune.soft, -tune.mask);
            }
        }
        float z = (float)(mask.size() / sum);
        for (float& v : mask) v *= z;
    }
    Sums of(const Polygon& q) const {
        Sums r;
        double t[10] = {};
        spans(edges_of(q, w, h), 0, h, [&](int y, int xl, int xr) {
            const double *a = &pre[(((size_t)w + 1) * y + xl) * k], *b = &pre[(((size_t)w + 1) * y + xr + 1) * k];
            r.n += xr - xl + 1;
            for (int j = 0; j < 5; j++) t[j] += b[j] - a[j];
            if (!smooth) return;
            for (int j = 5; j < 10; j++) t[j] += b[j] - a[j];
            double m = (b[0] - a[0]) * y;
            r.y += m; r.yy += m * y; r.xy += (b[5] - a[5]) * y;
            for (int j = 0; j < 3; j++) r.cy[j] += (b[1 + j] - a[1 + j]) * y;
        });
        r.w = t[0]; r.e = t[4]; r.x = t[5]; r.xx = t[6];
        for (int j = 0; j < 3; j++) { r.c[j] = t[1 + j]; r.cx[j] = t[7 + j]; }
        return r;
    }
    double cost(const Polygon& q, double price) const {
        Sums s = of(q);
        if (s.w <= 0) return 0;
        double e = s.e, gain = -price, gx, gy;
        for (int j = 0; j < 3; j++) { e -= wt[j] * s.c[j] * s.c[j] / s.w; if (smooth) gain += wt[j] * s.slope(j, gx, gy); }
        return std::max(0., e - std::max(0., gain));
    }
    double cost(const Polygon& q) const { return cost(q, 6 * lam); }
};

// t[k] is across the edge v[k] -> v[k + 1]
struct Tri { uint32_t v[3]; int32_t t[3]; };

// cocircular ties go to the diagonal at the smallest point so the mesh is unique
bool in_circle(Pt a, Pt b, Pt c, Pt d) {
    int64_t t = incircle(a, b, c, d);
    if (t) return t > 0;
    Pt m = std::min({a, b, c, d});
    if (m == d) return true;
    return (m == a ? cross(b, c, d) : m == b ? cross(c, a, d) : cross(a, b, d)) < 0;
}

struct Mesh {
    struct Edge { uint32_t u, v; int32_t out; };
    struct Step { int32_t t; int first, k; };
    struct Undo { int kind; uint32_t i; Tri t; double cost; };
    vector<Pt> p;
    vector<Tri> tri;
    vector<int32_t> at;
    vector<uint32_t> spare, stamp, dirty;
    vector<double> cost;
    vector<uint8_t> stale;
    vector<Undo> log;
    vector<Edge> ring;
    vector<Step> st;
    vector<int32_t> hole;
    const Field* rs = nullptr;
    double total = 0;
    bool open = false, logging = false;

    Mesh(int w, int h, const Field* rs = nullptr) : rs(rs) {
        p = {{0, 0}, {w - 1, 0}, {w - 1, h - 1}, {0, h - 1}};
        at.assign(4, 0);
        ring.clear();
        if (in_circle(p[0], p[1], p[2], p[3])) {
            put(-1, {{0, 1, 3}, {-1, 1, -1}});
            put(-1, {{1, 2, 3}, {-1, -1, 0}});
        } else {
            put(-1, {{0, 1, 2}, {-1, -1, 1}});
            put(-1, {{0, 2, 3}, {0, -1, -1}});
        }
        for (int i = 0; i < 2; i++) for (uint32_t v : tri[i].v) at[v] = i;
        settle();
    }
    bool alive(uint32_t i) const { return tri[i].v[0] != NONE; }
    Polygon poly(uint32_t i) const {
        Polygon q{};
        q.n = 3;
        for (int k = 0; k < 3; k++) { q.s[k] = tri[i].v[k]; q.v[k] = p[q.s[k]]; }
        return q;
    }
    void touch(uint32_t i) {
        stamp[i]++;
        if (!rs || stale[i]) return;
        stale[i] = 1;
        total -= cost[i];
        dirty.push_back(i);
    }
    int32_t put(int32_t i, const Tri& t) {
        if (i < 0 && !spare.empty()) {
            i = (int32_t)spare.back();
            spare.pop_back();
            if (logging) log.push_back({3, (uint32_t)i, {}, 0});
        }
        if (i < 0) {
            i = (int32_t)tri.size();
            tri.push_back({{NONE, NONE, NONE}, {-1, -1, -1}});
            stamp.push_back(0); cost.push_back(0); stale.push_back(0);
            if (logging) log.push_back({4, 0, {}, 0});
        }
        if (logging) log.push_back({0, (uint32_t)i, tri[i], stale[i] ? -1 : cost[i]});
        tri[i] = t;
        touch(i);
        return i;
    }
    void free_tri(int32_t i) {
        put(i, {{NONE, NONE, NONE}, {-1, -1, -1}});
        spare.push_back((uint32_t)i);
        if (logging) log.push_back({2, 0, {}, 0});
    }
    void set_at(uint32_t v, int32_t t) {
        if (logging) log.push_back({1, v, {{(uint32_t)at[v], 0, 0}, {}}, 0});
        at[v] = t;
    }
    // neighbour o sees the edge u -> v reversed
    void join(int32_t o, uint32_t u, uint32_t v, int32_t i) {
        if (o < 0) return;
        for (int k = 0; k < 3; k++) if (tri[o].v[k] == v && tri[o].v[(k + 1) % 3] == u) {
            if (logging) log.push_back({5, (uint32_t)o, {{(uint32_t)k, 0, 0}, {tri[o].t[k], 0, 0}}, 0});
            tri[o].t[k] = i;
        }
    }
    void settle() {
        for (uint32_t i : dirty) {
            stale[i] = 0;
            cost[i] = alive(i) ? rs->cost(poly(i)) : 0;
            total += cost[i];
        }
        dirty.clear();
    }
    void begin() { log.clear(); logging = true; }
    void commit() { log.clear(); logging = false; }
    void rollback(double was) {
        for (size_t j = log.size(); j-- > 0;) {
            const Undo& u = log[j];
            if (u.kind == 0) { tri[u.i] = u.t; if (u.cost >= 0) cost[u.i] = u.cost; stale[u.i] = 0; stamp[u.i]++; }
            else if (u.kind == 1) at[u.i] = (int32_t)u.t.v[0];
            else if (u.kind == 2) spare.pop_back();
            else if (u.kind == 3) spare.push_back(u.i);
            else if (u.kind == 4) { tri.pop_back(); stamp.pop_back(); cost.pop_back(); stale.pop_back(); }
            else tri[u.i].t[u.t.v[0]] = u.t.t[0];
        }
        dirty.clear();
        total = was;
        commit();
    }

    int32_t locate(Pt q, int32_t i) const {
        for (;;) {
            int k = 0;
            while (k < 3 && cross(p[tri[i].v[k]], p[tri[i].v[(k + 1) % 3]], q) >= 0) k++;
            if (k == 3) return i;
            i = tri[i].t[k];
        }
    }
    void carve(int32_t root, Pt q) {
        st.assign(1, {root, 0, 0});
        hole.assign(1, root);
        while (!st.empty()) {
            Step& s = st.back();
            if (s.k == (st.size() == 1 ? 3 : 2)) { st.pop_back(); continue; }
            int e = (s.first + s.k++) % 3;
            const Tri& T = tri[s.t];
            uint32_t u = T.v[e], v = T.v[(e + 1) % 3];
            int32_t o = T.t[e];
            if (o < 0) {
                if (cross(p[u], p[v], q) == 0) { open = true; ring.push_back({NONE, NONE, -1}); }
                else ring.push_back({u, v, -1});
                continue;
            }
            const Tri& O = tri[o];
            if (!in_circle(p[O.v[0]], p[O.v[1]], p[O.v[2]], q)) { ring.push_back({u, v, o}); continue; }
            int in = O.t[0] == s.t ? 0 : O.t[1] == s.t ? 1 : 2;
            hole.push_back(o);
            st.push_back({o, in + 1, 0});
        }
    }
    // false if a point is already there
    bool insert(uint32_t id, Pt q, int32_t hint) {
        int32_t r = locate(q, hint);
        for (uint32_t v : tri[r].v) if (p[v] == q) return false;
        ring.clear();
        open = false;
        carve(r, q);
        if (open) {
            size_t g = 0;
            while (ring[g].u != NONE) g++;
            std::rotate(ring.begin(), ring.begin() + g + 1, ring.end());
            ring.pop_back();
        }
        p[id] = q;
        size_t m = ring.size();
        while (hole.size() < m) hole.push_back(put(-1, {{0, 0, 0}, {-1, -1, -1}}));
        for (size_t k = 0; k < m; k++) {
            int32_t nx = k + 1 < m ? hole[k + 1] : open ? -1 : hole[0], pv = k ? hole[k - 1] : open ? -1 : hole[m - 1];
            put(hole[k], {{ring[k].u, ring[k].v, id}, {ring[k].out, nx, pv}});
            join(ring[k].out, ring[k].u, ring[k].v, hole[k]);
            set_at(ring[k].u, hole[k]);
            if (k + 1 == m) set_at(ring[k].v, hole[k]);
        }
        set_at(id, hole[0]);
        return true;
    }
    int back(int32_t o, int32_t i) const { return tri[o].t[0] == i ? 0 : tri[o].t[1] == i ? 1 : 2; }
    // corners of the two triangles at edge k in order around them
    bool quad(uint32_t i, int k, uint32_t (&q)[4]) const {
        const Tri& a = tri[i];
        const Tri& b = tri[a.t[k]];
        q[0] = a.v[(k + 2) % 3]; q[1] = a.v[k]; q[2] = b.v[(back(a.t[k], (int32_t)i) + 2) % 3]; q[3] = a.v[(k + 1) % 3];
        return cross(p[q[0]], p[q[1]], p[q[2]]) > 0 && cross(p[q[2]], p[q[3]], p[q[0]]) > 0;
    }
    // swap edge k for the other diagonal
    void flip(uint32_t i, int k) {
        uint32_t q[4];
        quad(i, k, q);
        int32_t a = (int32_t)i, b = tri[i].t[k];
        int j = back(b, a);
        int32_t n0 = tri[a].t[(k + 2) % 3], n1 = tri[b].t[(j + 1) % 3], n2 = tri[b].t[(j + 2) % 3], n3 = tri[a].t[(k + 1) % 3];
        tri[a] = {{q[0], q[1], q[2]}, {n0, n1, b}};
        tri[b] = {{q[2], q[3], q[0]}, {n2, n3, a}};
        if (n1 >= 0) tri[n1].t[back(n1, b)] = a;
        if (n3 >= 0) tri[n3].t[back(n3, a)] = b;
    }
    int slot(int32_t i, uint32_t v) const { return tri[i].v[0] == v ? 0 : tri[i].v[1] == v ? 1 : 2; }
    void remove(uint32_t id) {
        int32_t s = at[id], i = s;
        do { int32_t b = tri[i].t[slot(i, id)]; if (b < 0) break; i = b; } while (i != s);
        s = i;
        ring.clear();
        hole.clear();
        do {
            int k = slot(i, id);
            ring.push_back({tri[i].v[(k + 1) % 3], tri[i].v[(k + 2) % 3], tri[i].t[(k + 1) % 3]});
            hole.push_back(i);
            i = tri[i].t[(k + 2) % 3];
        } while (i >= 0 && i != s);
        if (i < 0) ring.push_back({ring.back().v, ring[0].u, -1});
        // clip delaunay ears
        while (ring.size() >= 3) {
            size_t m = ring.size(), e = 0;
            for (; e < m; e++) {
                Pt a = p[ring[e].u], b = p[ring[e].v], c = p[ring[(e + 1) % m].v];
                if (cross(a, b, c) <= 0) continue;
                bool ok = true;
                for (size_t j = 2; j + 1 < m && ok; j++) ok = !in_circle(a, b, c, p[ring[(e + j) % m].v]);
                if (ok) break;
            }
            Edge x = ring[e % m], y = ring[(e + 1) % m];
            int32_t n = hole.back();
            hole.pop_back();
            int32_t z = m == 3 ? ring[(e + 2) % m].out : -1;
            put(n, {{x.u, x.v, y.v}, {x.out, y.out, z}});
            join(x.out, x.u, x.v, n);
            join(y.out, y.u, y.v, n);
            if (m == 3) join(z, y.v, x.u, n);
            for (uint32_t v : tri[n].v) set_at(v, n);
            if (m == 3) break;
            ring[e] = {x.u, y.v, n};
            ring.erase(ring.begin() + (e + 1) % m);
        }
        for (int32_t f : hole) free_tri(f);
    }
};

// probability of a 0 in 15 bits
struct Bit {
    uint16_t p = 1 << 14, n = 0;
    void adapt(int b) {
        static const uint16_t rate[] = {21845, 13107, 9362, 7282, 5958, 5041, 4369, 3855, 3449, 3121, 2849, 2621, 2427, 2260, 2114, 1986, 1872, 1771, 1680, 1598, 1524, 1456, 1394, 1337, 1285};
        int r = rate[n];
        if (n < 24) n++;
        p = (uint16_t)std::clamp(p + (int)(((int64_t)((b ? 0 : 32768) - p) * r) >> 16), 200, 32568);
    }
};

struct Encoder {
    vector<uint8_t> out;
    uint64_t low = 0;
    uint32_t range = 0xFFFFFFFFu;
    uint8_t cache = 0;
    size_t held = 0;
    bool first = true;
    void shift() {
        if (low < 0xFF000000ull || low >> 32) {
            uint8_t c = (uint8_t)(low >> 32);
            if (!first) out.push_back((uint8_t)(cache + c));
            first = false;
            for (; held; held--) out.push_back((uint8_t)(0xFF + c));
            cache = (uint8_t)(low >> 24);
        } else held++;
        low = (low & 0x00FFFFFF) << 8;
    }
    int bit(Bit& c, int b) {
        uint32_t m = (range >> 15) * c.p;
        if (b) { low += m; range -= m; } else range = m;
        while (range < 1u << 24) { range <<= 8; shift(); }
        c.adapt(b);
        return b;
    }
    void finish() {
        // the value in range with the most trailing zeros
        for (int k = 31; k > 0; k--) {
            uint64_t v = (low + range - 1) >> k << k;
            if (v >= low) { low = v; break; }
        }
        for (int i = 0; i < 5; i++) shift();
        for (int i = 0; i < 4 && !out.empty() && !out.back(); i++) out.pop_back();
    }
};

struct Decoder {
    const uint8_t *d, *end;
    uint32_t code = 0, range = 0xFFFFFFFFu;
    int over = 0;
    Decoder(const uint8_t* d, size_t n) : d(d), end(d + n) { for (int i = 0; i < 4; i++) code = code << 8 | next(); }
    uint8_t next() { return d < end ? *d++ : (over++, 0); }
    bool bad() const { return over > 4; }
    int bit(Bit& c, int = 0) {
        uint32_t m = (range >> 15) * c.p;
        int b = code >= m;
        if (b) { code -= m; range -= m; } else range = m;
        while (range < 1u << 24) { range <<= 8; code = code << 8 | next(); }
        c.adapt(b);
        return b;
    }
};

double price(const Bit& c, int b) { return -std::log2((b ? 32768 - c.p : c.p) / 32768.0); }

// start states averaged over a few photos in 256ths
const uint8_t PRIOR_POINTS[] = {
    128, 253, 216, 120, 132, 251, 184, 128, 187, 235, 128, 128, 248, 128, 128, 128, 128, 252, 211, 116, 128, 248, 159, 128, 175, 236, 128, 128, 234,
    128, 128, 128, 128, 243, 205, 138, 128, 238, 181, 128, 165, 229, 128, 128, 203, 128, 128, 128, 128, 226, 182, 62, 116, 219, 95, 128, 160, 182,
    128, 128, 178, 128, 128, 128, 128, 206, 155, 58, 113, 195, 90, 128, 148, 156, 128, 128, 166, 128, 128, 128, 128, 180, 148, 73, 107, 174, 104, 128,
    136, 151, 128, 128, 149, 128, 128, 128, 114, 135, 139, 135, 125, 128, 175, 190, 201, 202, 196, 181, 195, 216, 229, 234, 238, 239,
};
const uint8_t PRIOR_COLOURS[] = {
    153, 212, 69, 128, 128, 69, 128, 128, 100, 128, 128, 81, 128, 128, 64, 128, 128, 74, 110, 128, 218, 128, 203, 243, 128, 232, 236, 128, 218, 194,
    128, 166, 134, 128, 115, 128, 133, 135, 226, 128, 225, 253, 128, 245, 253, 128, 241, 235, 128, 214, 169, 128, 160, 128, 142, 140, 119, 108, 128,
    143, 141, 131, 139, 128, 143, 128, 139, 122, 113, 103, 105, 101, 103, 108, 112, 113, 118, 114, 114, 180, 179, 159, 136, 115, 102, 98, 100, 99,
    102, 104, 107, 104, 108, 112, 116, 110, 112, 109, 112, 107, 108, 101, 107, 106, 108, 107, 111, 212, 167, 146, 129, 129, 127, 130, 122, 120, 123,
    115, 128, 116, 116, 213, 163, 140, 129, 124, 118, 121, 118, 123, 123, 120, 123, 111, 133, 152, 130, 129, 127, 126, 134, 133, 128, 128, 128, 128,
    128, 128, 128, 206, 147, 137, 136, 124, 125, 140, 128, 128, 128, 128, 128, 128, 128, 220, 164, 141, 131, 130, 126, 131, 119, 132, 140, 128, 128,
    128, 128, 179, 137, 130, 123, 127, 135, 128, 128, 128, 128, 128, 128, 128, 128, 100, 111, 121, 131, 133, 138, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 120, 134, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 139, 122, 128,
};
const uint8_t PRIOR_SLOPES[] = {
    157, 243, 220, 132, 168, 142, 122, 146, 87, 128, 135, 96, 253, 253, 172, 205, 194, 136, 142, 158, 124, 118, 120, 128, 124, 97, 221, 128, 153, 158,
    128, 149, 119, 128, 133, 120, 128, 109, 125, 128, 128, 135, 128, 128, 135, 128, 128, 128, 128, 128, 132, 128, 183, 141, 128, 171, 131, 128, 177,
    140, 128, 134, 134, 128, 133, 135, 219, 216, 188, 168, 140, 134, 158, 128, 128, 128, 128, 128, 128, 128, 215, 200, 175, 157, 145, 136, 137, 140,
    128, 128, 128, 128, 128, 128, 218, 164, 149, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 208, 165, 143, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
};
template <class M, size_t N> void prime(M& m, const uint8_t (&from)[N]) {
    static_assert(sizeof(M) == N * sizeof(Bit), "one start per bit");
    Bit* b = reinterpret_cast<Bit*>(&m);
    for (size_t i = 0; i < N; i++) { b[i].p = (uint16_t)(from[i] << 7); b[i].n = 4; }
}

struct Grid {
    int w, h, g, nx, ny, levels = 0;
    Grid(int w, int h, int g) : w(w), h(h), g(g), nx((w - 2 + g) / g + 1), ny((h - 2 + g) / g + 1) {
        while (1 << levels < std::max(nx, ny)) levels++;
    }
    Pt at(int x, int y) const { return {std::min(x * g, w - 1), std::min(y * g, h - 1)}; }
    Pt snap(Pt q, int l) const {
        auto f = [&](int v, int n) { int s = g << l, a = std::min(v / s * s, n - 1), b = std::min((v / s + 1) * s, n - 1); return v - a <= b - v ? a : b; };
        return {f(q.x, w), f(q.y, h)};
    }
    // how many levels up the cell stands for this point
    int level(Pt q) const {
        Pt c{(q.x + g - 1) / g, (q.y + g - 1) / g};
        int l = 0;
        while (l < top() && stand(c.x >> (l + 1), c.y >> (l + 1), l + 1) == c) l++;
        return l;
    }
    bool corner(int x, int y) const { return (x == 0 || x == nx - 1) && (y == 0 || y == ny - 1); }
    // cells up to this many levels up may stand for one point
    int top() const { return g == 1 ? 3 : g == 2 ? 2 : 1; }
    Pt stand(int x, int y, int l) const { return {(nx - 1) >> l == x ? nx - 1 : x << l, (ny - 1) >> l == y ? ny - 1 : y << l}; }
};

struct PointModel { Bit child[6][4][4], stop[3][6]; };

// quadtree occupancy from coarse to fine where a cell with one point can stop early
template <class C> bool code_points(C& c, const Grid& gr, bool old, vector<Pt>& cells) {
    constexpr bool dec = std::is_same<C, Decoder>::value;
    struct Node { Pt q; size_t a, b; };
    vector<Node> cur{{{0, 0}, 0, cells.size()}}, nxt;
    vector<Pt> out;
    vector<uint8_t> prev(1, 1), map;
    PointModel pm;
    prime(pm, PRIOR_POINTS);
    if (old) for (auto& near : pm.child) for (int rem = 0; rem < 4; rem++) for (int k = 0; k < 4; k++) { near[rem][k].p = (uint16_t)(k ? 26000 : std::max(1, rem) * 32768 / (rem + 1)); near[rem][k].n = 1; }
    Bit some;
    if (!c.bit(some, !cells.empty())) { cells.clear(); return true; }
    int pw = 1, ph = 1;
    for (int l = gr.levels - 1; l >= 0; l--) {
        int cw = ((gr.nx - 1) >> l) + 1, ch = ((gr.ny - 1) >> l) + 1;
        map.assign((size_t)cw * ch, 0);
        nxt.clear();
        auto up = [&](int x, int y) { return x >= 0 && y >= 0 && x < pw && y < ph && prev[(size_t)y * pw + x] ? 1 : 0; };
        for (Node& at : cur) {
            Pt q = at.q;
            int n4 = up(q.x - 1, q.y) + up(q.x + 1, q.y) + up(q.x, q.y - 1) + up(q.x, q.y + 1);
            int nd = up(q.x - 1, q.y - 1) + up(q.x + 1, q.y - 1) + up(q.x - 1, q.y + 1) + up(q.x + 1, q.y + 1);
            int nb = std::min((2 * n4 + nd + 1) / 2, 5), seen = 0;
            if (!old && l < gr.top()) {
                Pt z = gr.stand(q.x, q.y, l + 1);
                if (!gr.corner(z.x, z.y) && c.bit(pm.stop[l][nb], !dec && at.b == at.a + 1 && cells[at.a] == z)) { out.push_back(z); continue; }
            }
            Pt k[4];
            int nk = 0;
            for (int j = 0; j < 4; j++) {
                int x = q.x * 2 + (j & 1), y = q.y * 2 + (j >> 1);
                if (x < cw && y < ch && !(l == 0 && gr.corner(x, y))) k[nk++] = {x, y};
            }
            if (!nk) return false;
            size_t a = at.a;
            for (int j = 0; j < nk; j++) {
                size_t e = a;
                if (!dec) e = std::partition(cells.begin() + a, cells.begin() + at.b, [&](Pt p) { return p.x >> l == k[j].x && p.y >> l == k[j].y; }) - cells.begin();
                int b = 1;
                if (seen || j + 1 < nk) b = c.bit(pm.child[nb][nk - 1 - j][std::min(seen, 3)], e > a);
                map[(size_t)k[j].y * cw + k[j].x] = (uint8_t)b;
                seen += b;
                if (b) nxt.push_back({k[j], a, e});
                a = e;
            }
            if constexpr (dec) if (c.bad()) return false;
        }
        cur.swap(nxt);
        prev.swap(map);
        pw = cw; ph = ch;
    }
    for (Node& at : cur) out.push_back(at.q);
    cells.swap(out);
    return true;
}

// ycocg in 1/16 of a level
struct Ycc { int c[3]; };
Rgb to_rgb(Ycc v) {
    int t = v.c[0] - (v.c[2] >> 1), g = v.c[2] + t, b = t - (v.c[1] >> 1), r = b + v.c[1];
    auto u = [](int x) { return (uint8_t)std::clamp((x + 8) >> 4, 0, 255); };
    return {u(r), u(g), u(b)};
}

uint32_t isqrt(uint64_t v) {
    uint64_t r = 0;
    for (uint64_t b = 1ull << 31; b; b >>= 1) if ((r + b) * (r + b) <= v) r += b;
    return (uint32_t)r;
}

constexpr int MAX_STEP = 79;
// in 1/16 of a level for one pixel
uint32_t base_step(int q) {
    static const uint32_t s[8] = {64, 70, 76, 83, 91, 99, 108, 117};
    return s[q & 7] << (q >> 3);
}

constexpr int CH[3] = {148, 362, 296};   // 256ths with even error in rgb
struct ColourModel { Bit side[2], zero[3][6][3], sign[3][3], mag[3][3][14], exp[3][16], low[3]; };
struct SlopeModel { Bit use[4][3], tint[2], zero[4][4][3], sign[4], mag[4][14], exp[2][16], low[2]; };

// the bits one signed number goes through
struct Number { Bit *zero, *sign, *mag, *exp, *low; };
template <class C> int code_number(C& c, Number m, int q) {
    int a = std::abs(q);
    if (!c.bit(*m.zero, a > 0)) return 0;
    int neg = c.bit(*m.sign, q < 0), k = 1;
    while (k < 15 && c.bit(m.mag[k - 1], a > k)) k++;
    if (k == 15) {
        int r = a - 14, n = 0;
        while (n < 15 && c.bit(m.exp[n], r >> (n + 1) != 0)) n++;
        int v = 1;
        for (int i = n - 1; i >= 0; i--) v = v * 2 + c.bit(*m.low, r >> i & 1);
        k = v + 14;
    }
    return neg ? -k : k;
}
double cost_number(Number m, int q) {
    int a = std::abs(q);
    double r = price(*m.zero, a > 0);
    if (!a) return r;
    r += price(*m.sign, q < 0);
    for (int k = 1; k < 15; k++) { r += price(m.mag[k - 1], a > k); if (a == k) break; }
    return a < 15 ? r : r + 2 * std::log2(a - 14.0) + 1;
}
int less(int v) { return v - (v > 0) + (v < 0); }

// left to right in strips
vector<uint32_t> tri_order(const Mesh& m, int strip) {
    vector<std::pair<uint64_t, uint32_t>> key;
    for (uint32_t i = 0; i < m.tri.size(); i++) {
        Pt a = m.p[m.tri[i].v[0]], b = m.p[m.tri[i].v[1]], c = m.p[m.tri[i].v[2]];
        key.push_back({(uint64_t)((a.y + b.y + c.y) / strip) << 32 | (uint32_t)(a.x + b.x + c.x), i});
    }
    std::sort(key.begin(), key.end());
    vector<uint32_t> out;
    for (auto& k : key) out.push_back(k.second);
    return out;
}

// base is the colour at the centroid and c the change at each corner
struct Fill { int n = 0; bool done = false; Ycc base{}, c[4]{}; };

// one polygon per triangle or pair
struct Tiles { Mesh mesh{2, 2}; vector<uint32_t> order; vector<Polygon> polys; };
void tile(Tiles& t, const vector<int32_t>& mate) {
    vector<uint8_t> gone(t.mesh.tri.size(), 0);
    for (int32_t o : mate) if (o >= 0) gone[o] = 1;
    vector<uint32_t> keep;
    for (uint32_t i : t.order) {
        if (gone[i]) continue;
        keep.push_back(i);
        t.polys.push_back(t.mesh.poly(i));
        if (mate.empty() || mate[i] < 0) continue;
        uint32_t q[4];
        for (int k = 0; k < 3; k++) if (t.mesh.tri[i].t[k] == mate[i]) t.mesh.quad(i, k, q);
        Polygon& a = t.polys.back();
        a.n = 4;
        for (int k = 0; k < 4; k++) { a.s[k] = q[k]; a.v[k] = t.mesh.p[q[k]]; }
    }
    t.order.swap(keep);
}

// want is null in the decoder
template <class C> bool code_colours(C& c, const Tiles& m, int w, int h, int quant, bool old, const Field* want, double lam, vector<Fill>& fill) {
    ColourModel cm;
    if (!old) prime(cm, PRIOR_COLOURS);
    struct Near { Ycc v; int w; };
    vector<vector<Near>> around(m.mesh.p.size());
    uint32_t base = base_step(quant);
    fill.assign(m.polys.size(), {});
    for (size_t z = 0; z < m.polys.size(); z++) {
        const Polygon& q = m.polys[z];
        int64_t n = 0;
        Sums ps;
        if (want) { ps = want->of(q); n = (int64_t)ps.n; }
        else spans(edges_of(q, w, h), 0, h, [&](int, int xl, int xr) { n += xr - xl + 1; });
        if (!n) continue;
        uint32_t root = isqrt((uint64_t)n << 16);
        int step[3];
        for (int j = 0; j < 3; j++) step[j] = (int)std::clamp<uint64_t>((uint64_t)base * CH[j] / root, 8, 4096);
        double t[3] = {0, 0, 0};
        for (int j = 0; j < 3 && want; j++) t[j] = 16 * ps.c[j] / ps.w;
        // only the darker or lighter neighbours count when they disagree
        int64_t s[2][4] = {};
        int lo = INT32_MAX, hi = INT32_MIN;
        for (int k = 0; k < q.n; k++) for (auto& a : around[q.s[k]]) { lo = std::min(lo, a.v.c[0]); hi = std::max(hi, a.v.c[0]); }
        bool any = hi >= lo, split = any && hi - lo > 3 * step[0];
        for (int k = 0; k < q.n; k++) for (auto& a : around[q.s[k]]) {
            int64_t* sum = s[split && a.v.c[0] > (lo + hi) / 2];
            for (int j = 0; j < 3; j++) sum[j] += (int64_t)a.v.c[j] * a.w;
            sum[3] += a.w;
        }
        Ycc v{{2040, 0, 0}};
        int side = 0;
        if (split) {
            double d[2] = {0, 0};
            for (int k = 0; k < 2 && want; k++) for (int j = 0; j < 3; j++) { double e = (double)s[k][j] / s[k][3] - t[j]; d[k] += want->wt[j] * e * e; }
            int heavy = s[1][3] > s[0][3];
            side = c.bit(cm.side[std::max(s[0][3], s[1][3]) > 3 * std::min(s[0][3], s[1][3])], (d[1] < d[0]) != heavy) != heavy;
        }
        if (any) for (int j = 0; j < 3; j++) v.c[j] = (int)floor_div(s[side][j], s[side][3]);
        int left = any ? 0 : 1;
        for (int j = 0; j < 3; j++) {
            int act = 5;
            if (any) { int d = (hi - lo) * 2 / step[j]; act = d < 1 ? 0 : d < 4 ? 1 : d < 12 ? 2 : d < 32 ? 3 : d < 96 ? 4 : 5; }
            Number num{&cm.zero[j][act][left], &cm.sign[j][left], cm.mag[j][std::min(act / 2, 2)], cm.exp[j], &cm.low[j]};
            // the encoder rounds down more often than up
            auto level = [&](int r) { return r * step[j] + (old || !r ? 0 : r > 0 ? step[j] >> 4 : -(step[j] >> 4)); };
            int r = 0;
            if (want) {
                double bestj = 1e300;
                int r0 = (int)std::lround((t[j] - v.c[j]) / step[j]);
                for (int cand : {r0, less(r0), 0}) {
                    double e = (t[j] - v.c[j] - level(cand)) / 16, J = want->wt[j] * ps.w * e * e + lam * cost_number(num, cand);
                    if (J < bestj) { bestj = J; r = cand; }
                }
            }
            r = code_number(c, num, r);
            v.c[j] = std::clamp(v.c[j] + level(r), j ? -4080 : 0, 4080);
            left = r ? 2 : left;
        }
        fill[z].n = (int)n;
        fill[z].base = v;
        for (int k = 0; k < q.n; k++) around[q.s[k]].push_back({v, (int)std::min<uint32_t>(root / 64 + 1, 4096)});
        if constexpr (std::is_same<C, Decoder>::value) if (c.bad()) return false;
    }
    return true;
}

// slopes come after all the colours so both sides of an edge are known
template <class C> bool code_slopes(C& c, const Tiles& m, int quant, const Field* want, double lam, vector<Fill>& fill) {
    SlopeModel sm;
    prime(sm, PRIOR_SLOPES);
    uint32_t base = base_step(quant);
    vector<vector<std::pair<uint32_t, int>>> star(m.mesh.p.size());
    for (uint32_t i = 0; i < m.polys.size(); i++) if (fill[i].n) for (int k = 0; k < m.polys[i].n; k++) star[m.polys[i].s[k]].push_back({i, k});
    for (uint32_t i = 0; i < m.polys.size(); i++) {
        Fill& f = fill[i];
        if (!f.n) continue;
        const Polygon& q = m.polys[i];
        uint32_t root = isqrt((uint64_t)f.n << 16);
        // a guess at the corner colours from the close ones around each corner
        int near = (int)std::min<uint64_t>((uint64_t)base * 888 / root, 1 << 20), left = 0;
        int p[4][3];
        for (int k = 0; k < q.n; k++) {
            int64_t s[3] = {}, n = 0;
            for (auto& [o, at] : star[q.s[k]]) {
                const Fill& g = fill[o];
                const Polygon& r = m.polys[o];
                if (g.done && (r.s[(at + 1) % r.n] == q.s[(k + q.n - 1) % q.n] || r.s[(at + r.n - 1) % r.n] == q.s[(k + 1) % q.n])) left = std::max(left, g.c[0].c[0] || g.c[1].c[0] ? 2 : 1);
                if (std::abs(g.base.c[0] - f.base.c[0]) > near) continue;
                for (int j = 0; j < 3; j++) s[j] += g.base.c[j] + g.c[at].c[j];
                n++;
            }
            for (int j = 0; j < 3; j++) p[k][j] = (int)floor_div(s[j], n);
        }
        // two directions with even error over the polygon
        int step = (int)std::clamp<uint64_t>((uint64_t)base * 666 / root, 8, 4096), sa = q.n == 3 ? step * 5 / 2 : step * 7 / 5, sb = step * 7 / 5, u = 0;
        if (q.n == 3) { for (int k = 1; k < 3; k++) if (std::abs(3 * p[k][0] - p[0][0] - p[1][0] - p[2][0]) > std::abs(3 * p[u][0] - p[0][0] - p[1][0] - p[2][0])) u = k; }
        else u = std::abs(p[1][0] - p[3][0]) > std::abs(p[0][0] - p[2][0]);
        int v = (u + 1) % q.n, w = (u + 2) % q.n, x = (u + 3) % q.n;
        auto along = [&](int j, int64_t& a, int64_t& b) {
            a = q.n == 3 ? 2 * p[u][j] - p[v][j] - p[w][j] : p[u][j] - p[w][j];
            b = p[v][j] - p[q.n == 3 ? w : x][j];
        };
        int64_t pa, pb;
        along(0, pa, pb);
        int64_t len = std::max(std::abs(pa) * 4 / sa, std::abs(pb) * 4 / sb), area = 0, mx = 0, my = 0;
        int big = len < 1 ? 0 : len < 3 ? 1 : len < 8 ? 2 : 3;
        // centre of a quad in 16ths
        if (q.n == 4) {
            int64_t a0 = cross(q.v[0], q.v[1], q.v[2]), a1 = cross(q.v[0], q.v[2], q.v[3]);
            area = a0 + a1;
            mx = floor_div(16 * (a0 * (q.v[0].x + q.v[1].x + q.v[2].x) + a1 * (q.v[0].x + q.v[2].x + q.v[3].x)), 3 * area);
            my = floor_div(16 * (a0 * (q.v[0].y + q.v[1].y + q.v[2].y) + a1 * (q.v[0].y + q.v[2].y + q.v[3].y)), 3 * area);
        }
        // corner offsets of one channel
        auto corners = [&](int j, int use, int a, int b, int* o) {
            int64_t A = 0, B = 0;
            if (use) along(j, A, B);
            A += a * (int64_t)sa * CH[j] / CH[0]; B += b * (int64_t)sb * CH[j] / CH[0];
            auto lim = [](int64_t x) { return (int)std::clamp<int64_t>(x, -8160, 8160); };
            if (q.n == 3) { A = floor_div(A, 3); B = floor_div(B - A, 2); o[u] = lim(A); o[v] = lim(B); o[w] = lim(-A - B); return; }
            A = std::clamp<int64_t>(A, -16320, 16320); B = std::clamp<int64_t>(B, -16320, 16320);
            Pt d{q.v[w].x - q.v[u].x, q.v[w].y - q.v[u].y}, e{q.v[x].x - q.v[v].x, q.v[x].y - q.v[v].y};
            int64_t gx = B * d.y - A * e.y, gy = A * e.x - B * d.x;
            for (int k = 0; k < 4; k++) o[k] = lim(floor_div(gx * (16 * q.v[k].x - mx) + gy * (16 * q.v[k].y - my), 16 * area));
        };
        auto num = [&](int j, int k, int use, int a) {
            int z = k ? (a ? 2 : 0) : j ? 0 : left, t = k + 2 * (j > 0);
            return Number{&sm.zero[t][use ? big : 0][z], &sm.sign[t], sm.mag[t], sm.exp[j > 0], &sm.low[j > 0]};
        };
        int use = 0, tint = 0, r[3][2] = {};
        if (want) {
            Sums s = want->of(q);
            // a bit more contrast than the plain fit
            for (int j = 0; j < 3; j++) { s.cx[j] += 0.1 * (s.cx[j] - s.x * s.c[j] / s.w); s.cy[j] += 0.1 * (s.cy[j] - s.y * s.c[j] / s.w); }
            double bestj = 1e300;
            auto error = [&](int j, int use, int a, int b) {
                int o[4];
                corners(j, use, a, b, o);
                // the plane through the corners
                double gx, gy, x0 = 0, y0 = 0;
                Pt a0 = q.v[0], a1 = q.v[1], a2 = q.v[2];
                if (q.n == 3) {
                    double t = 16.0 * cross(a0, a1, a2), h1 = o[1] - o[0], h2 = o[2] - o[0];
                    gx = (h1 * (a2.y - a0.y) - h2 * (a1.y - a0.y)) / t; gy = (h2 * (a1.x - a0.x) - h1 * (a2.x - a0.x)) / t;
                    x0 = (a0.x + a1.x + a2.x) / 3.; y0 = (a0.y + a1.y + a2.y) / 3.;
                } else {
                    Pt a3 = q.v[3];
                    double t = 16.0 * area, h = o[0] - o[2], g = o[1] - o[3];
                    gx = (g * (a2.y - a0.y) - h * (a3.y - a1.y)) / t; gy = (h * (a3.x - a1.x) - g * (a2.x - a0.x)) / t;
                    x0 = mx / 16.; y0 = my / 16.;
                }
                return want->wt[j] * s.err(j, f.base.c[j] / 16.0 - gx * x0 - gy * y0, gx, gy);
            };
            // cheapest pair for one channel from the minimum of the quadratic through six samples
            auto search = [&](int j, int t, int* out) {
                double e0 = error(j, t, 0, 0), ap = error(j, t, 16, 0), am = error(j, t, -16, 0), bp = error(j, t, 0, 16), bm = error(j, t, 0, -16), ab = error(j, t, 16, 16);
                double haa = (ap + am - 2 * e0) / 256 + 1e-9, hbb = (bp + bm - 2 * e0) / 256 + 1e-9, ga = (ap - am) / 32, gb = (bp - bm) / 32;
                double hab = (ab - e0 - 16 * ga - 16 * gb - 128 * haa - 128 * hbb) / 256, det = haa * hbb - hab * hab, low = 1e300;
                int a0 = 0, b0 = 0;
                if (det > 1e-12 * haa * hbb) {
                    a0 = (int)std::lround(std::clamp((gb * hab - ga * hbb) / det, -400., 400.));
                    b0 = (int)std::lround(std::clamp((ga * hab - gb * haa) / det, -400., 400.));
                }
                for (int x : {a0, less(a0), 0}) for (int y : {b0, less(b0), 0}) {
                    double J = error(j, t, x, y) + lam * (cost_number(num(j, 0, t, 0), x) + cost_number(num(j, 1, t, x), y));
                    if (J < low) { low = J; out[0] = x; out[1] = y; }
                }
                return low;
            };
            for (int t = 0; t < 2; t++) {
                int z[3][2];
                double J = lam * price(sm.use[big][left], t) + search(0, t, z[0]);
                double plain = error(1, t, 0, 0) + error(2, t, 0, 0) + lam * price(sm.tint[t], 0), more = search(1, t, z[1]) + search(2, t, z[2]) + lam * price(sm.tint[t], 1);
                J += std::min(plain, more);
                if (J < bestj) { bestj = J; use = t; tint = more < plain; memcpy(r, z, sizeof r); }
            }
        }
        use = c.bit(sm.use[big][left], use);
        tint = c.bit(sm.tint[use], tint);
        for (int j = 0; j < 3; j++) {
            if (j && !tint) r[j][0] = r[j][1] = 0;
            else for (int k = 0; k < 2; k++) r[j][k] = code_number(c, num(j, k, use, r[j][0]), r[j][k]);
            int o[4];
            corners(j, use, r[j][0], r[j][1], o);
            for (int k = 0; k < q.n; k++) f.c[k].c[j] = o[k];
        }
        f.done = true;
        if constexpr (std::is_same<C, Decoder>::value) if (c.bad()) return false;
    }
    return true;
}

vector<Polygon> polygons(const Tiles& m, const vector<Fill>& fill) {
    vector<Polygon> polys;
    for (size_t z = 0; z < m.polys.size(); z++) if (fill[z].n) { polys.push_back(m.polys[z]); polys.back().color = to_rgb(fill[z].base); }
    return polys;
}

// each polygon with its colour slope at any size
void draw(Image& out, const Tiles& m, const vector<Fill>& fill, int w, int h) {
    vector<Polygon> polys;
    vector<Fill> from;
    for (size_t i = 0; i < m.polys.size(); i++) if (fill[i].n) for (int k = 2; k < m.polys[i].n; k++) {
        const Polygon& q = m.polys[i];
        Polygon t{};
        t.n = 3;
        from.push_back(fill[i]);
        for (int j = 0; j < 3; j++) {
            int a = j ? k - 2 + j : 0;
            t.v[j] = {map_px(q.v[a].x, w, out.w), map_px(q.v[a].y, h, out.h)};
            from.back().c[j] = fill[i].c[a];
        }
        polys.push_back(t);
    }
    parallel_for((int)polys.size(), [&](int i0, int i1) {
        for (int i = i0; i < i1; i++) {
            const Polygon& q = polys[i];
            const Fill& f = from[i];
            int64_t area = cross(q.v[0], q.v[1], q.v[2]);
            if (area <= 0) continue;
            spans(edges_of(q, out.w, out.h), 0, out.h, [&](int y, int xl, int xr) {
                Rgb* row = &out.px[(size_t)y * out.w];
                int64_t v[3] = {}, d[3] = {};
                for (int j = 0; j < 3; j++) for (int k = 0; k < 3; k++) {
                    Pt a = q.v[(k + 1) % 3], b = q.v[(k + 2) % 3];
                    v[j] += cross(a, b, Pt{xl, y}) * f.c[k].c[j];
                    d[j] += (int64_t)(a.y - b.y) * f.c[k].c[j];
                }
                for (int x = xl; x <= xr; x++) {
                    Ycc z;
                    for (int j = 0; j < 3; j++) { z.c[j] = f.base.c[j] + (int)floor_div(v[j], area); v[j] += d[j]; }
                    row[x] = to_rgb(z);
                }
            });
        }
    });
}

// three tap blur both ways with a / 64 on each side
void soften(Image& o, int a) {
    if (!a) return;
    auto mix = [&](Rgb p, Rgb q, Rgb r) {
        auto f = [&](int x, int y, int z) { return (uint8_t)((y * (64 - 2 * a) + (x + z) * a + 32) >> 6); };
        return Rgb{f(p.r, q.r, r.r), f(p.g, q.g, r.g), f(p.b, q.b, r.b)};
    };
    for (int y = 0; y < o.h; y++) {
        Rgb* r = &o.px[(size_t)y * o.w];
        Rgb was = r[0];
        for (int x = 0; x < o.w; x++) { Rgb now = r[x]; r[x] = mix(was, now, r[std::min(x + 1, o.w - 1)]); was = now; }
    }
    vector<Rgb> was(o.px.begin(), o.px.begin() + o.w);
    for (int y = 0; y < o.h; y++) {
        Rgb *r = &o.px[(size_t)y * o.w], *next = y + 1 < o.h ? r + o.w : r;
        for (int x = 0; x < o.w; x++) { Rgb now = r[x]; r[x] = mix(was[x], now, next[x]); was[x] = now; }
    }
}
constexpr int BLUR = 5;

// angles across an edge in tenths of a half turn where up to 9 is delaunay
int bend(const Mesh& m, const uint32_t (&q)[4]) {
    static const int COT[9] = {3152, 1409, 744, 333, 0, -333, -744, -1409, -3152};
    auto at = [&](uint32_t a, int64_t& c, int64_t& d) {
        Pt o = m.p[a], u = m.p[q[1]], v = m.p[q[3]];
        c = std::abs(cross(o, u, v));
        d = (int64_t)(u.x - o.x) * (v.x - o.x) + (int64_t)(u.y - o.y) * (v.y - o.y);
    };
    int64_t c0, d0, c1, d1;
    at(q[0], c0, d0);
    at(q[2], c1, d1);
    int64_t re = d0 * d1 - c0 * c1, im = c0 * d1 + c1 * d0;
    int n = im < 0 ? 10 : 0;
    if (n) { re = -re; im = -im; }
    while (std::max(std::abs(re), im) >> 40) { re /= 2; im /= 2; }
    for (int c : COT) n += re * 1024 <= c * im;
    return std::min(n, 13);
}

struct ShapeModel { Bit any, flip[2][14][3], join[3][7][3]; };

// flips that lead from the delaunay mesh to the wanted one
template <class C, class F> bool code_flips(C& c, ShapeModel& sm, Mesh& m, F&& wanted) {
    vector<uint8_t> hot(m.tri.size(), 1), next;
    for (int pass = 0;; pass++) {
        next.assign(m.tri.size(), 0);
        bool any = false;
        for (uint32_t i = 0; i < m.tri.size(); i++) for (int k = 0; k < 3; k++) {
            int32_t o = m.tri[i].t[k];
            uint32_t q[4];
            if (o <= (int32_t)i || !(hot[i] || hot[o]) || !m.quad(i, k, q)) continue;
            if constexpr (std::is_same<C, Decoder>::value) if (c.bad()) return false;
            if (!c.bit(sm.flip[pass > 0][bend(m, q)][next[i] + next[o]], wanted(q))) continue;
            m.flip(i, k);
            next[i] = next[o] = 1;
            any = true;
            break;
        }
        if (!any) return true;
        hot.swap(next);
    }
}

// pairs of triangles drawn as one quad and mate is the other half
template <class C, class F> void code_joins(C& c, ShapeModel& sm, const Mesh& m, const vector<uint32_t>& order, F&& wanted, vector<int32_t>& mate) {
    mate.assign(m.tri.size(), -1);
    vector<uint8_t> seen(m.tri.size(), 0);
    for (uint32_t i : order) {
        if (seen[i]) continue;
        seen[i] = 1;
        struct Side { int64_t len; int k; uint32_t q[4]; } s[3];
        int n = 0;
        for (int k = 0; k < 3; k++) {
            int32_t o = m.tri[i].t[k];
            if (o < 0 || seen[o] || !m.quad(i, k, s[n].q)) continue;
            Pt a = m.p[s[n].q[1]], b = m.p[s[n].q[3]];
            s[n].len = (int64_t)(a.x - b.x) * (a.x - b.x) + (int64_t)(a.y - b.y) * (a.y - b.y);
            s[n++].k = k;
        }
        std::sort(s, s + n, [](const Side& a, const Side& b) { return a.len != b.len ? a.len > b.len : a.k < b.k; });
        for (int j = 0; j < n; j++) if (c.bit(sm.join[j][bend(m, s[j].q) / 2][n - 1], wanted(s[j].q))) {
            mate[i] = m.tri[i].t[s[j].k];
            seen[mate[i]] = 2;
            break;
        }
    }
}

Mesh build(const Grid& gr, const vector<Pt>& cells) {
    Mesh m(gr.w, gr.h);
    int32_t hint = 0;
    for (Pt q : cells) {
        m.p.push_back({});
        m.at.push_back(0);
        uint32_t id = (uint32_t)m.p.size() - 1;
        m.insert(id, gr.at(q.x, q.y), hint);
        hint = m.at[id];
    }
    return m;
}

struct Fit {
    const Image& src;
    Field rs;
    Grid gr;
    Mesh m;
    struct Item { double key; uint32_t t, stamp; bool operator<(const Item& o) const { return key != o.key ? key < o.key : t > o.t; } };
    std::priority_queue<Item> heap;
    vector<uint32_t> gone;
    size_t count = 0;

    Fit(const Image& img, int g, bool smooth) : src(img), rs(img, smooth), gr(img.w, img.h, g), m(img.w, img.h, &rs) {}
    void push(uint32_t i) { if (m.alive(i) && m.cost[i] > 0) heap.push({m.cost[i], i, m.stamp[i]}); }
    // centroid of the error left in a triangle
    Pt split(uint32_t i) const {
        Polygon q = m.poly(i);
        Sums s = rs.of(q);
        if (s.w <= 0) return q.v[0];
        double g[3][3];
        for (int j = 0; j < 3; j++) {
            g[j][1] = g[j][2] = 0;
            if (rs.smooth) s.slope(j, g[j][1], g[j][2]);
            g[j][0] = (s.c[j] - g[j][1] * s.x - g[j][2] * s.y) / s.w;
        }
        double sw = 0, sx = 0, sy = 0;
        spans(edges_of(q, gr.w, gr.h), 0, gr.h, [&](int y, int xl, int xr) {
            const float *row = &rs.px[(size_t)y * gr.w * 3], *mask = &rs.mask[(size_t)y * gr.w];
            double rw = 0;
            for (int x = xl; x <= xr; x++) {
                double e = 0;
                for (int j = 0; j < 3; j++) { double d = row[3 * x + j] - g[j][0] - g[j][1] * x - g[j][2] * y; e += rs.wt[j] * d * d; }
                e *= mask[x];
                rw += e; sx += e * x;
            }
            sw += rw; sy += rw * y;
        });
        return sw > 0 ? gr.snap({(int)std::lround(sx / sw), (int)std::lround(sy / sw)}, 1) : q.v[0];
    }
    // split the worst triangle until there are n points
    void grow(size_t n) {
        heap = {};
        for (uint32_t i = 0; i < m.tri.size(); i++) push(i);
        while (count < n && !heap.empty()) {
            Item it = heap.top();
            heap.pop();
            if (it.stamp != m.stamp[it.t]) continue;
            if (gone.empty()) {
                gone.push_back((uint32_t)m.p.size());
                m.p.push_back({});
                m.at.push_back(-1);
            }
            Polygon q = m.poly(it.t);
            Pt mid = gr.snap({(q.v[0].x + q.v[1].x + q.v[2].x) / 3, (q.v[0].y + q.v[1].y + q.v[2].y) / 3}, 0);
            if (!m.insert(gone.back(), split(it.t), (int32_t)it.t) && !m.insert(gone.back(), mid, (int32_t)it.t)) continue;
            gone.pop_back();
            count++;
            vector<uint32_t> d = m.dirty;
            m.settle();
            for (uint32_t i : d) push(i);
        }
    }
    bool live(uint32_t v) const { return v >= 4 && m.at[v] >= 0; }
    double loss(uint32_t v) {
        double was = m.total;
        m.begin();
        m.remove(v);
        m.settle();
        double d = m.total - was;
        m.rollback(was);
        return d;
    }
    // drop the points that matter least
    void prune(size_t n) {
        if (count <= n) return;
        std::priority_queue<std::pair<double, uint32_t>> least;
        for (uint32_t v = 4; v < m.p.size(); v++) if (live(v)) least.push({-loss(v), v});
        while (count > n) {
            uint32_t v = least.top().second;
            least.pop();
            double now = -loss(v);
            if (!least.empty() && now < least.top().first) { least.push({now, v}); continue; }
            m.remove(v);
            m.at[v] = -1;
            m.settle();
            gone.push_back(v);
            count--;
        }
    }
    double error() const {
        double t = 0;
        for (uint32_t i = 0; i < m.tri.size(); i++) if (m.alive(i)) t += rs.cost(m.poly(i), 0);
        return t;
    }
    double bits[4] = {}, lam = 0;
    // put bits and error on one scale
    void reprice() {
        double e = error() / std::max<size_t>(count, 1);
        lam = rs.tune.point * e;
        double n[4] = {1, 1, 1, 1}, rest = 4, b = 0;
        for (uint32_t v = 4; v < m.p.size(); v++) if (live(v)) { n[gr.level(m.p[v])]++; rest++; }
        for (int l = gr.top(); l > 0; l--) { bits[l] = b - std::log2(n[l] / rest); b += 2 - std::log2(1 - n[l] / rest); rest -= n[l]; }
        bits[0] = b;
        if (!rs.smooth) return;
        rs.lam = rs.tune.lam * rs.tune.step * e;
        m.total = 0;
        for (uint32_t i = 0; i < m.tri.size(); i++) m.total += m.cost[i] = m.alive(i) ? rs.cost(m.poly(i)) : 0;
    }
    // move points on the finest cells and on one more level or all of them while the error and the bits fall
    enum { ALL = -1 };
    void relax(int level) {
        static const int D[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
        reprice();
        for (uint32_t v = 4; v < m.p.size(); v++) {
            if (!live(v)) continue;
            Pt from = m.p[v], best = from;
            double was = m.total, low = was + lam * bits[gr.level(from)] - 1e-6;
            auto move = [&](Pt q) {
                const Tri& t = m.tri[m.at[v]];
                uint32_t near = t.v[0] == v ? t.v[1] : t.v[0];
                m.remove(v);
                bool ok = m.insert(v, q, m.at[near]);
                m.settle();
                return ok;
            };
            auto attempt = [&](Pt q) {
                double p = lam * bits[gr.level(q)];
                if (q == from || q == best || p >= low) return;
                m.begin();
                if (move(q) && m.total + p < low) { low = m.total + p; best = q; }
                m.rollback(was);
                m.p[v] = from;
            };
            auto around = [&](Pt c, int l) {
                int s = gr.g << l;
                for (auto& d : D) attempt(gr.snap({std::clamp(c.x + d[0] * s, 0, gr.w - 1), std::clamp(c.y + d[1] * s, 0, gr.h - 1)}, l));
            };
            for (int l = gr.top(); l >= 0; l--) {
                Pt c = gr.snap(from, l);
                attempt(c);
                if (!l || l == level || level == ALL) around(c, l);
            }
            if (best == from) continue;
            around(Pt(best), gr.level(best));
            move(best);
        }
    }
    void tune(size_t n, int effort) {
        grow(n);
        int rounds = (int)std::clamp<size_t>((size_t)effort * 5000 / std::max<size_t>(n, 1), 1, std::max(effort, 1));
        bool wide = effort > 8 || n < 500;
        for (int k = 0; k < rounds; k++) {
            relax(n > 20000 ? 0 : wide ? ALL : k % (gr.top() + 1));
            prune(n - (size_t)(n * rs.tune.prune * (rounds - k) / rounds));
            grow(n);
        }
        relax(0);
    }
    vector<Pt> cells() const {
        vector<Pt> c;
        for (uint32_t v = 4; v < m.p.size(); v++) if (live(v)) c.push_back({(m.p[v].x + gr.g - 1) / gr.g, (m.p[v].y + gr.g - 1) / gr.g});
        return c;
    }
    // colour step that spends bits as well as another point would
    int step() const { return std::clamp((int)std::lround(8 * std::log2(std::sqrt(rs.tune.step * error() / std::max<size_t>(count, 1)) / 4 + 1e-9)), 0, MAX_STEP); }
};

uint16_t crc16(const uint8_t* d, size_t n, uint16_t c = 0xFFFF) {
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(d[i] << 8);
        for (int k = 0; k < 8; k++) c = (uint16_t)(c & 0x8000 ? c << 1 ^ 0x1021 : c << 1);
    }
    return c;
}

constexpr size_t HEADER = 11;
constexpr int MAX_PIXELS = 1 << 27;

// polygon sides the encoder is after
struct Sides {
    int cell, nx;
    vector<std::array<Pt, 2>> at;
    vector<vector<uint32_t>> bucket;
    vector<uint32_t> stamp;
    uint32_t turn = 0;
    static std::array<Pt, 2> key(Pt a, Pt b) { return b < a ? std::array<Pt, 2>{b, a} : std::array<Pt, 2>{a, b}; }
    template <class F> void cells(Pt a, Pt b, F&& f) const {
        for (int y = std::min(a.y, b.y) / cell; y <= std::max(a.y, b.y) / cell; y++) for (int x = std::min(a.x, b.x) / cell; x <= std::max(a.x, b.x) / cell; x++) f((size_t)y * nx + x);
    }
    Sides(const vector<Polygon>& polys, int w, int h) : cell(std::max(4, (int)std::sqrt((double)w * h / (polys.size() + 1)))), nx(w / cell + 1), bucket((size_t)nx * (h / cell + 1)) {
        for (auto& q : polys) for (int k = 0; k < q.n; k++) at.push_back(key(q.v[k], q.v[(k + 1) % q.n]));
        std::sort(at.begin(), at.end());
        at.erase(std::unique(at.begin(), at.end()), at.end());
        for (uint32_t i = 0; i < at.size(); i++) cells(at[i][0], at[i][1], [&](size_t b) { bucket[b].push_back(i); });
        stamp.assign(at.size(), 0);
    }
    bool has(Pt a, Pt b) const { return std::binary_search(at.begin(), at.end(), key(a, b)); }
    int crossings(Pt a, Pt b) {
        if (has(a, b)) return 0;
        int n = 0;
        turn++;
        cells(a, b, [&](size_t c) {
            for (uint32_t i : bucket[c]) if (stamp[i] != turn) {
                stamp[i] = turn;
                Pt u = at[i][0], v = at[i][1];
                if (a == u || a == v || b == u || b == v) continue;
                int64_t p = cross(a, b, u), q = cross(a, b, v), r = cross(u, v, a), s = cross(u, v, b);
                n += ((p > 0) != (q > 0) || !p || !q) && ((r > 0) != (s > 0) || !r || !s) && (p || q);
            }
        });
        return n;
    }
};

struct Coded { vector<uint8_t> bytes; Tiles tiles; vector<Fill> fill; size_t point_bytes = 0; };

void seal(vector<uint8_t>& b) {
    uint16_t c = crc16(b.data() + HEADER, b.size() - HEADER, crc16(b.data(), HEADER - 2));
    b[HEADER - 2] = (uint8_t)c;
    b[HEADER - 1] = (uint8_t)(c >> 8);
}

// flips and joins that pay for their bits
vector<Polygon> reshape(const Fit& f, Mesh m) {
    double bit = f.error() / std::max<size_t>(f.count, 1);
    static const double FL = K("FL", 0.1), JN = K("JN", 0.12);
    auto cost = [&](uint32_t i) { return f.rs.cost(m.poly(i)); };
    vector<double> c(m.tri.size());
    vector<uint8_t> hot(m.tri.size(), 1), next;
    for (uint32_t i = 0; i < m.tri.size(); i++) c[i] = cost(i);
    for (int pass = 0; pass < 6; pass++) {
        bool any = false;
        next.assign(m.tri.size(), 0);
        for (uint32_t i = 0; i < m.tri.size(); i++) for (int k = 0; k < 3; k++) {
            int32_t o = m.tri[i].t[k];
            uint32_t q[4];
            if (o <= (int32_t)i || !(hot[i] || hot[o]) || !m.quad(i, k, q)) continue;
            double was = c[i] + c[o], toll = bit * FL * (bend(m, q) < 10 ? 1 : -1);
            Polygon a{}, b{};
            a.n = b.n = 3;
            for (int j = 0; j < 3; j++) { a.v[j] = m.p[q[j]]; b.v[j] = m.p[q[(j + 2) % 4]]; }
            double ca = f.rs.cost(a), cb = f.rs.cost(b);
            if (ca + cb + toll >= was - 1e-6) continue;
            m.flip(i, k);
            c[i] = ca; c[o] = cb;
            next[i] = next[o] = 1;
            any = true;
            break;
        }
        if (!any) break;
        hot.swap(next);
    }
    struct Join { double loss; uint32_t i; int k; Polygon q; };
    vector<Join> joins;
    for (uint32_t i = 0; i < m.tri.size() && !f.rs.smooth; i++) for (int k = 0; k < 3; k++) {
        int32_t o = m.tri[i].t[k];
        uint32_t q[4];
        if (o <= (int32_t)i || !m.quad(i, k, q)) continue;
        Polygon a{};
        a.n = 4;
        for (int j = 0; j < 4; j++) { a.s[j] = q[j]; a.v[j] = m.p[q[j]]; }
        double loss = f.rs.cost(a) - c[i] - c[o];
        if (loss < bit * JN) joins.push_back({loss, i, k, a});
    }
    std::sort(joins.begin(), joins.end(), [](const Join& a, const Join& b) { return a.loss != b.loss ? a.loss < b.loss : a.i != b.i ? a.i < b.i : a.k < b.k; });
    vector<uint8_t> used(m.tri.size(), 0);
    vector<Polygon> out;
    for (auto& j : joins) {
        int32_t o = m.tri[j.i].t[j.k];
        if (used[j.i] || used[o]) continue;
        used[j.i] = used[o] = 1;
        out.push_back(j.q);
    }
    for (uint32_t i = 0; i < m.tri.size(); i++) if (!used[i]) out.push_back(m.poly(i));
    return out;
}

Coded write_mesh(const Grid& gr, const Field& rs, vector<Pt> cells, const vector<Polygon>* want, const Fit* fit, int quant) {
    Encoder e;
    code_points(e, gr, false, cells);
    size_t points = e.out.size();
    double d = base_step(quant) / 16.0, lam = rs.tune.lam * d * d;
    Tiles t;
    t.mesh = build(gr, cells);
    Sides sides(want ? *want : reshape(*fit, t.mesh), gr.w, gr.h);
    ShapeModel sm;
    auto& p = t.mesh.p;
    code_flips(e, sm, t.mesh, [&](const uint32_t (&q)[4]) { int n = sides.crossings(p[q[1]], p[q[3]]); return n && sides.crossings(p[q[0]], p[q[2]]) < n; });
    size_t shape = e.out.size();
    t.order = tri_order(t.mesh, 96);
    vector<int32_t> mate;
    code_joins(e, sm, t.mesh, t.order, [&](const uint32_t (&q)[4]) { return !sides.has(p[q[1]], p[q[3]]); }, mate);
    tile(t, mate);
    size_t joined = e.out.size();
    vector<Fill> fill;
    code_colours(e, t, gr.w, gr.h, quant, false, &rs, lam, fill);
    if (rs.smooth) code_slopes(e, t, quant, &rs, lam, fill);
    if (getenv("SHOW")) fprintf(stderr, "points %zu:%zu flips %zu joins %zu colours %zu polys %zu quant %d\n", cells.size(), points, shape - points, joined - shape, e.out.size() - joined, t.order.size(), quant);
    e.finish();
    int w = gr.w - 1, h = gr.h - 1;
    vector<uint8_t> b = {'L', 'P', 'C', (uint8_t)(2 << 4 | (gr.g - 1)), (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)h, (uint8_t)(h >> 8), (uint8_t)(rs.smooth << 7 | quant), 0, 0};
    b.insert(b.end(), e.out.begin(), e.out.end());
    seal(b);
    return {std::move(b), std::move(t), std::move(fill), points};
}

int grid_for(const Image& img, size_t n) {
    double gap = std::sqrt((double)img.size() / std::max<size_t>(n, 1));
    return gap >= 40 ? 3 : gap >= 18 ? 2 : 1;
}

// the polygon fit with the prices of this format
template <int N> struct Rated {
    struct Sum {
        double s[N] = {};
        Sum& operator+=(const Sum& o) { for (int c = 0; c < N; c++) s[c] += o.s[c]; return *this; }
        Sum& operator-=(const Sum& o) { for (int c = 0; c < N; c++) s[c] -= o.s[c]; return *this; }
        friend Sum operator+(Sum a, const Sum& b) { return a += b; }
        friend Sum operator-(Sum a, const Sum& b) { return a -= b; }
    };
    static constexpr bool RATE = true;
    const Field& rs;
    const Grid& gr;
    int w, h;
    double bit = 0, bits[4] = {}, lam = 0;
    Rated(const Field& rs, const Grid& gr) : rs(rs), gr(gr), w(gr.w), h(gr.h) {}
    void add(Sum& r, int y, int c) const {
        const double* a = &rs.pre[(((size_t)w + 1) * y + c) * rs.k];
        if (N == 5) { for (int k = 0; k < 5; k++) r.s[k] += a[k]; return; }
        for (int k = 0; k < 10; k++) r.s[k] += a[k];
        r.s[N - 6] += a[0] * y; r.s[N - 5] += a[5] * y; r.s[N - 4] += a[0] * y * y;
        for (int k = 0; k < 3; k++) r.s[N - 3 + k] += a[1 + k] * y;
    }
    Sums plane(const Sum& a) const {
        Sums r;
        r.w = a.s[0]; r.e = a.s[4]; r.x = a.s[N - 11]; r.xx = a.s[N - 10]; r.y = a.s[N - 6]; r.xy = a.s[N - 5]; r.yy = a.s[N - 4];
        for (int j = 0; j < 3; j++) { r.c[j] = a.s[1 + j]; r.cx[j] = a.s[N - 9 + j]; r.cy[j] = a.s[N - 3 + j]; }
        return r;
    }
    double error(const Sum& a) const {
        if (a.s[0] < 1e-6) return 0;
        double e = a.s[4];
        for (int j = 0; j < 3; j++) e -= rs.wt[j] * a.s[1 + j] * a.s[1 + j] / a.s[0];
        if (N > 5) {
            Sums r = plane(a);
            double gain = -6 * lam, gx, gy;
            for (int j = 0; j < 3; j++) gain += rs.wt[j] * r.slope(j, gx, gy);
            e -= std::max(0., gain);
        }
        return std::max(0., e);
    }
    template <class F> void pixels(const Sum& a, const Polygon& q, F&& f) const {
        double d = std::max(a.s[0], 1e-6);
        double m[3][3] = {};
        Sums r;
        if (N > 5) r = plane(a);
        for (int j = 0; j < 3; j++) {
            if (N > 5) r.slope(j, m[j][1], m[j][2]);
            m[j][0] = (a.s[1 + j] - m[j][1] * r.x - m[j][2] * r.y) / d;
        }
        spans(edges_of(q, w, h), 0, h, [&](int y, int xl, int xr) {
            for (int x = xl; x <= xr; x++) {
                size_t i = (size_t)y * w + x;
                double e = 0;
                for (int j = 0; j < 3; j++) { double z = rs.px[3 * i + j] - m[j][0] - m[j][1] * x - m[j][2] * y; e += rs.wt[j] * z * z; }
                f(x, y, (float)(e * rs.mask[i]));
            }
        });
    }
    Pt snap(Pt a, int l) const { return gr.snap(a, l); }
    int top() const { return gr.top(); }
    int unit() const { return gr.g; }
    double pay(Pt a) const { return bit * bits[gr.level(a)]; }
};

template <int N> struct Quilt {
    Field rs;
    Grid gr;
    Rated<N> on;
    fit::Mesh<Rated<N>> f;
    Quilt(const Image& img, int g) : rs(img, N > 5), gr(img.w, img.h, g), on(rs, gr), f(on) {}
    vector<Pt> points() const { vector<Pt> r; for (size_t v = 4; v < f.p.size(); v++) if (!f.star[v].empty()) r.push_back(f.p[v]); return r; }
    void reprice(double share) {
        static const double SC = K("SC", 0.4), RP = K("RP", N > 5 ? 11 : 8), RO = K("RO", 2), RB = K("RB", 0);
        on.bit = SC * share / 14.4;
        double n[4] = {1, 1, 1, 1}, rest = 4, b = RB;
        for (Pt a : points()) { n[gr.level(a)]++; rest++; }
        for (int l = 0; l < 4; l++) on.bits[l] = 0;
        // about nine bits place a point
        double base = std::log2(std::exp(1.) * rs.mask.size() / rest) ;
        for (int l = gr.top(); l > 0; l--) { on.bits[l] = b - std::log2(n[l] / rest); b += 2 - std::log2(1 - n[l] / rest); rest -= n[l]; }
        on.bits[0] = b;
        base -= 2 * std::log2(gr.g * (1 << gr.top()));
        for (int l = 0; l <= gr.top(); l++) on.bits[l] += base;
        f.price = on.bit * RP;
        on.lam = on.bit * K("SL", 1);
        for (size_t i = 0; i < f.q.size(); i++) if (N > 5 && f.q[i].n) f.err[i] = on.error(f.sums(f.q[i]));
        f.odd = on.bit * RO;
    }
    void run(int goal, int rounds) {
        reprice(0.25 * f.total() / std::max(goal, 1));
        f.grow(goal);
        f.wide = fit::WIDE;
        reprice(0.6 * f.total() / f.count);
        for (int r = 0; r < rounds; r++) {
            f.move(goal, 2, true);
            f.shrink((int)(goal * (1 - 0.5 * (rounds - r) / rounds)));
            f.grow(goal);
            reprice(0.6 * f.total() / f.count);
        }
        for (int k = 0; k < 3; k++) { f.move(goal, 3, k == 0); f.grow(goal); }
    }
    void resize(int goal) { f.shrink(goal); f.grow(goal); reprice(0.6 * f.total() / f.count); f.move(goal, 2, false); }
    int step() const { return std::clamp((int)std::lround(8 * std::log2(std::sqrt(K("QP", N > 5 ? 0.2 : 0.32) * f.total() / std::max<size_t>(points().size(), 1)) / 4 + 1e-9)), 0, MAX_STEP); }
    Coded write(int quant) const {
        vector<Pt> cells;
        for (Pt a : points()) cells.push_back({(a.x + gr.g - 1) / gr.g, (a.y + gr.g - 1) / gr.g});
        vector<Polygon> polys;
        for (auto& a : f.q) if (a.n) polys.push_back(a);
        return write_mesh(gr, rs, cells, &polys, nullptr, quant);
    }
};

Coded write_lpc(const Fit& f, int quant) { return write_mesh(f.gr, f.rs, f.cells(), nullptr, &f, quant); }

bool fits_format(const Image& img) {
    return img.w >= 2 && img.h >= 2 && img.w <= MAX_DIM && img.h <= MAX_DIM && img.size() <= (size_t)MAX_PIXELS;
}
vector<uint8_t> finish(const Image& img, const Field& rs, const Grid& gr, int quant, Coded& c, Image* recon, LpcInfo* info) {
    vector<Polygon> polys = polygons(c.tiles, c.fill);
    if (info) *info = {(int)c.tiles.mesh.p.size() - 4, (int)polys.size(), gr.g, quant, c.point_bytes, c.bytes.size() - HEADER - c.point_bytes};
    if (!rs.smooth) {
        if (recon) { *recon = Image(gr.w, gr.h); rasterize(*recon, polys); }
        return std::move(c.bytes);
    }
    Image plain(gr.w, gr.h), best;
    draw(plain, c.tiles, c.fill, gr.w, gr.h);
    double low = 1e300;
    for (int k = 0; k < 4; k++) {
        Image o = plain;
        soften(o, k * BLUR);
        double e = 0;
        for (size_t i = 0; i < o.size(); i++) { int r = o.px[i].r - img.px[i].r, g = o.px[i].g - img.px[i].g, b = o.px[i].b - img.px[i].b; e += rs.mask[i] * (r * r + g * g + b * b); }
        if (e < low) { low = e; best = std::move(o); c.bytes[3] = (uint8_t)(2 << 4 | k << 2 | (gr.g - 1)); }
    }
    seal(c.bytes);
    if (recon) *recon = std::move(best);
    return std::move(c.bytes);
}
template <int N> vector<uint8_t> quilt(const Image& img, size_t max_bytes, int rounds, Image* recon, LpcInfo* info) {
    int n = (int)(max_bytes * 8 / (N > 5 ? 26 : 19));
    Quilt<N> f(img, grid_for(img, (size_t)n));
    f.run(n, rounds);
    Coded c;
    int q = 0;
    for (int it = 0; it < 6; it++) {
        c = f.write(q = f.step());
        if (c.bytes.size() <= max_bytes && c.bytes.size() * 100 > max_bytes * 98) break;
        n = (int)(f.f.count * std::clamp(max_bytes * 0.992 / c.bytes.size(), 0.3, 3.));
        f.resize(n);
    }
    while (q < MAX_STEP && c.bytes.size() > max_bytes) c = f.write(++q);
    return c.bytes.size() > max_bytes ? vector<uint8_t>() : finish(img, f.rs, f.gr, q, c, recon, info);
}
}

vector<uint8_t> encode_lpc(const Image& img, const Params& p, Image* recon, LpcInfo* info) {
    if (!fits_format(img)) return {};
    size_t n = (size_t)std::max(p.points, 0);
    Fit f(img, grid_for(img, n), p.smooth);
    f.tune(n, p.effort);
    Coded c = write_lpc(f, f.step());
    return finish(img, f.rs, f.gr, f.step(), c, recon, info);
}

vector<uint8_t> encode_lpc_size(const Image& img, const Params& p, size_t max_bytes, Image* recon, LpcInfo* info) {
    if (!fits_format(img)) return {};
    if (K("POLY", 0) > 0) {
        vector<uint8_t> b = p.smooth ? quilt<16>(img, max_bytes, (int)K("POLY", 0), recon, info) : quilt<5>(img, max_bytes, (int)K("POLY", 0), recon, info);
        if (!b.empty()) return b;
    }
    size_t n = max_bytes * 8 / 22;
    auto rescale = [&](const Fit& f, size_t size) { return (size_t)(f.count * std::clamp((double)max_bytes / size, 0.3, 3.0)); };
    {
        Fit f(img, grid_for(img, n), p.smooth);
        for (int i = 0; i < 4; i++) {
            f.prune(n);
            f.grow(n);
            n = rescale(f, write_lpc(f, f.step()).bytes.size());
        }
    }
    Fit f(img, grid_for(img, n), p.smooth);
    f.tune(n, p.effort);
    for (int i = 0; i < 4; i++) {
        size_t size = write_lpc(f, f.step()).bytes.size();
        if (size <= max_bytes && size * 100 >= max_bytes * 99) break;
        n = rescale(f, size);
        f.prune(n);
        f.grow(n);
        if (n < 20000 && i < 2) f.relax(0);
    }
    for (;;) {
        int mid = f.step(), end = f.count ? std::min(mid + 6, MAX_STEP) : MAX_STEP, q = mid;
        Coded c = write_lpc(f, q);
        while (c.bytes.size() > max_bytes && q < end) c = write_lpc(f, ++q);
        if (c.bytes.size() <= max_bytes) {
            while (q <= mid && q > 0 && q + 6 > mid) {
                Coded finer = write_lpc(f, q - 1);
                if (finer.bytes.size() > max_bytes) break;
                c = std::move(finer);
                q--;
            }
            return finish(img, f.rs, f.gr, q, c, recon, info);
        }
        if (!f.count) return {};
        f.prune(f.count - f.count / 20 - 1);
    }
}

namespace {
struct Decoded { int w = 0, h = 0, blur = 0; bool smooth = false; Tiles tiles; vector<Fill> fill; };
bool parse(const uint8_t* d, size_t n, Decoded& o) {
    if (n < HEADER || memcmp(d, "LPC", 3)) return false;
    int version = d[3] >> 4, quant = d[8] & 127;
    bool old = version == 1;
    if (version < 1 || version > 2 || (d[3] & 3) > 2 || (old && (d[3] & 12 || d[8] >> 7)) || quant > MAX_STEP) return false;
    if (crc16(d + HEADER, n - HEADER, crc16(d, HEADER - 2)) != (d[HEADER - 2] | d[HEADER - 1] << 8)) return false;
    o.w = (d[4] | d[5] << 8) + 1;
    o.h = (d[6] | d[7] << 8) + 1;
    o.smooth = d[8] >> 7;
    o.blur = (d[3] >> 2 & 3) * BLUR;
    if (o.w < 2 || o.h < 2 || o.w > MAX_DIM || o.h > MAX_DIM || (int64_t)o.w * o.h > MAX_PIXELS) return false;
    Decoder c(d + HEADER, n - HEADER);
    Grid gr(o.w, o.h, old ? 1 << (d[3] & 3) : (d[3] & 3) + 1);
    vector<Pt> cells;
    if (!code_points(c, gr, old, cells)) return false;
    Mesh& m = o.tiles.mesh = build(gr, cells);
    ShapeModel sm;
    vector<int32_t> mate;
    auto none = [](const uint32_t (&)[4]) { return false; };
    if (!old && !code_flips(c, sm, m, none)) return false;
    o.tiles.order = tri_order(m, 96);
    if (!old) code_joins(c, sm, m, o.tiles.order, none, mate);
    tile(o.tiles, mate);
    return code_colours(c, o.tiles, o.w, o.h, quant, old, nullptr, 0, o.fill) && (!o.smooth || code_slopes(c, o.tiles, quant, nullptr, 0, o.fill));
}
}

bool decode_lpc_mesh(const uint8_t* d, size_t n, int& w, int& h, vector<Polygon>& polys, bool* smooth) {
    Decoded o;
    if (!parse(d, n, o)) return false;
    w = o.w;
    h = o.h;
    polys = polygons(o.tiles, o.fill);
    if (smooth) *smooth = o.smooth;
    return true;
}
bool decode_lpc(const uint8_t* d, size_t n, Image& out, int W, int H) {
    Decoded o;
    if (!parse(d, n, o)) return false;
    out = Image(W ? W : o.w, H ? H : o.h);
    if (o.smooth) draw(out, o.tiles, o.fill, o.w, o.h);
    else out = render_scaled(polygons(o.tiles, o.fill), o.w, o.h, out.w, out.h, 1, {0, 0, 0});
    if (out.w == o.w && out.h == o.h) soften(out, o.blur);
    return true;
}

double psnr(const Image& a, const Image& b) {
    if (a.w != b.w || a.h != b.h || !a.size()) return 0;
    double s = 0;
    for (size_t i = 0; i < a.size(); i++) {
        int r = a.px[i].r - b.px[i].r, g = a.px[i].g - b.px[i].g, l = a.px[i].b - b.px[i].b;
        s += r * r + g * g + l * l;
    }
    return s ? 10 * std::log10(65025.0 * 3 * a.size() / s) : 99;
}

size_t jpeg_size(const Image& img, double min_psnr, int* quality) {
    vector<uint8_t> buf;
    auto good = [&](int q) {
        buf.clear();
        stbi_write_jpg_to_func([](void* c, void* d, int n) {
            auto v = (vector<uint8_t>*)c;
            v->insert(v->end(), (uint8_t*)d, (uint8_t*)d + n);
        }, &buf, img.w, img.h, 3, img.px.data(), q);
        int w, h, n;
        uint8_t* d = stbi_load_from_memory(buf.data(), (int)buf.size(), &w, &h, &n, 3);
        if (!d) return false;
        Image o(w, h);
        memcpy(o.px.data(), d, o.size() * 3);
        stbi_image_free(d);
        return psnr(img, o) >= min_psnr;
    };
    int lo = 1, hi = 101;
    while (lo < hi) { int mid = (lo + hi) / 2; if (good(mid)) hi = mid; else lo = mid + 1; }
    while (lo > 1 && lo <= 100 && good(lo - 1)) lo--;
    if (quality) *quality = lo > 100 ? 0 : lo;
    if (lo > 100) return 0;
    good(lo);
    return buf.size();
}
