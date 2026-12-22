#include "raster.h"

#include <cmath>
#include <cstring>
#include <queue>

#include "third_party/stb_image.h"
#include "third_party/stb_image_write.h"

using std::vector;

namespace {
constexpr uint32_t NONE = UINT32_MAX;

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
    const RowSums* rs = nullptr;
    double total = 0;
    bool open = false, logging = false;

    Mesh(int w, int h, const RowSums* rs = nullptr) : rs(rs) {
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
            cost[i] = alive(i) ? rs->of(poly(i)).sse() : 0;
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

struct Grid {
    int w, h, g, nx, ny, levels = 0;
    Grid(int w, int h, int g) : w(w), h(h), g(g), nx((w - 2 + g) / g + 1), ny((h - 2 + g) / g + 1) {
        while (1 << levels < std::max(nx, ny)) levels++;
    }
    Pt at(int x, int y) const { return {std::min(x * g, w - 1), std::min(y * g, h - 1)}; }
    int near(int v, int n) const { int k = v / g, a = std::min(k * g, n - 1), b = std::min((k + 1) * g, n - 1); return v - a <= b - v ? a : b; }
    Pt snap(Pt q) const { return {near(q.x, w), near(q.y, h)}; }
    bool corner(int x, int y) const { return (x == 0 || x == nx - 1) && (y == 0 || y == ny - 1); }
};

// quadtree occupancy from coarse to fine
template <class C> bool code_points(C& c, const Grid& gr, vector<Pt>& cells) {
    constexpr bool dec = std::is_same<C, Decoder>::value;
    vector<Pt> cur{{0, 0}}, nxt;
    vector<uint8_t> prev(1, 1), map;
    vector<Bit> ctx(8 * 16);
    for (size_t i = 0; i < ctx.size(); i++) { int rem = (int)(i >> 2 & 3); ctx[i].p = (uint16_t)(i & 3 ? 26000 : std::max(1, rem) * 32768 / (rem + 1)); ctx[i].n = 1; }
    Bit some;
    if (!c.bit(some, !cells.empty())) { cells.clear(); return true; }
    int pw = 1, ph = 1;
    for (int l = gr.levels - 1; l >= 0; l--) {
        int cw = ((gr.nx - 1) >> l) + 1, ch = ((gr.ny - 1) >> l) + 1;
        map.assign((size_t)cw * ch, 0);
        if (!dec) for (Pt q : cells) map[(size_t)(q.y >> l) * cw + (q.x >> l)] = 1;
        nxt.clear();
        auto up = [&](int x, int y) { return x >= 0 && y >= 0 && x < pw && y < ph && prev[(size_t)y * pw + x] ? 1 : 0; };
        for (Pt q : cur) {
            int n4 = up(q.x - 1, q.y) + up(q.x + 1, q.y) + up(q.x, q.y - 1) + up(q.x, q.y + 1);
            int nd = up(q.x - 1, q.y - 1) + up(q.x + 1, q.y - 1) + up(q.x - 1, q.y + 1) + up(q.x + 1, q.y + 1);
            int nb = std::min((2 * n4 + nd + 1) / 2, 5), seen = 0;
            Pt k[4];
            int nk = 0;
            for (int j = 0; j < 4; j++) {
                int x = q.x * 2 + (j & 1), y = q.y * 2 + (j >> 1);
                if (x < cw && y < ch && !(l == 0 && gr.corner(x, y))) k[nk++] = {x, y};
            }
            if (!nk) return false;
            for (int j = 0; j < nk; j++) {
                uint8_t& m = map[(size_t)k[j].y * cw + k[j].x];
                int b = 1;
                if (seen || j + 1 < nk) b = c.bit(ctx[(size_t)nb * 16 + (nk - 1 - j) * 4 + std::min(seen, 3)], m);
                m = (uint8_t)b;
                seen += b;
                if (b) nxt.push_back(k[j]);
            }
            if constexpr (dec) if (c.bad()) return false;
        }
        cur.swap(nxt);
        prev.swap(map);
        pw = cw; ph = ch;
    }
    cells = cur;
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

struct ColourModel { Bit side[2], zero[3][6][3], sign[3][3], mag[3][3][14], exp[3][16], low[3]; };

template <class C> int code_residual(C& c, ColourModel& m, int ch, int act, int left, int q) {
    int a = std::abs(q), g = std::min(act / 2, 2);
    if (!c.bit(m.zero[ch][act][left], a > 0)) return 0;
    int neg = c.bit(m.sign[ch][left], q < 0), k = 1;
    while (k < 15 && c.bit(m.mag[ch][g][k - 1], a > k)) k++;
    if (k == 15) {
        int r = a - 14, n = 0;
        while (n < 15 && c.bit(m.exp[ch][n], r >> (n + 1) != 0)) n++;
        int v = 1;
        for (int i = n - 1; i >= 0; i--) v = v * 2 + c.bit(m.low[ch], r >> i & 1);
        k = v + 14;
    }
    return neg ? -k : k;
}
double cost_residual(const ColourModel& m, int ch, int act, int left, int q) {
    int a = std::abs(q), g = std::min(act / 2, 2);
    double r = price(m.zero[ch][act][left], a > 0);
    if (!a) return r;
    r += price(m.sign[ch][left], q < 0);
    for (int k = 1; k < 15; k++) { r += price(m.mag[ch][g][k - 1], a > k); if (a == k) break; }
    return a < 15 ? r : r + 2 * std::log2(a - 14.0) + 1;
}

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

// want is null in the decoder
template <class C> bool code_colours(C& c, const Mesh& m, int w, int h, int quant, const RowSums* want, double lam, vector<Polygon>& polys) {
    ColourModel cm;
    struct Near { Ycc v; int w; };
    vector<vector<Near>> around(m.p.size());
    static const int CH[3] = {148, 362, 296};   // 256ths with even error in rgb
    static const double WT[3] = {3, 0.5, 0.75};
    uint32_t base = base_step(quant);
    polys.clear();
    for (uint32_t i : tri_order(m, 96)) {
        Polygon q = m.poly(i);
        int64_t n = 0;
        PolySums ps;
        if (want) { ps = want->of(q); n = (int64_t)ps.n; }
        else spans(edges_of(q, w, h), 0, h, [&](int, int xl, int xr) { n += xr - xl + 1; });
        if (!n) continue;
        uint32_t root = isqrt((uint64_t)n << 16);
        int step[3];
        for (int j = 0; j < 3; j++) step[j] = (int)std::clamp<uint64_t>((uint64_t)base * CH[j] / root, 8, 4096);
        double t[3] = {0, 0, 0};
        if (want) {
            double r = (double)ps.s[0] / n, g = (double)ps.s[1] / n, b = (double)ps.s[2] / n;
            t[0] = 4 * (r + 2 * g + b); t[1] = 16 * (r - b); t[2] = 8 * (2 * g - r - b);
        }
        // only the darker or lighter neighbours count when they disagree
        int64_t s[2][4] = {};
        int lo = INT32_MAX, hi = INT32_MIN;
        for (int k = 0; k < 3; k++) for (auto& a : around[q.s[k]]) { lo = std::min(lo, a.v.c[0]); hi = std::max(hi, a.v.c[0]); }
        bool any = hi >= lo, split = any && hi - lo > 3 * step[0];
        for (int k = 0; k < 3; k++) for (auto& a : around[q.s[k]]) {
            int64_t* z = s[split && a.v.c[0] > (lo + hi) / 2];
            for (int j = 0; j < 3; j++) z[j] += (int64_t)a.v.c[j] * a.w;
            z[3] += a.w;
        }
        Ycc v{{2040, 0, 0}};
        int side = 0;
        if (split) {
            double d[2] = {0, 0};
            for (int z = 0; z < 2 && want; z++) for (int j = 0; j < 3; j++) { double e = (double)s[z][j] / s[z][3] - t[j]; d[z] += WT[j] * e * e; }
            int heavy = s[1][3] > s[0][3];
            side = c.bit(cm.side[std::max(s[0][3], s[1][3]) > 3 * std::min(s[0][3], s[1][3])], (d[1] < d[0]) != heavy) != heavy;
        }
        if (any) for (int j = 0; j < 3; j++) v.c[j] = (int)floor_div(s[side][j], s[side][3]);
        int left = any ? 0 : 1;
        for (int j = 0; j < 3; j++) {
            int act = 5;
            if (any) { int d = (hi - lo) * 2 / step[j]; act = d < 1 ? 0 : d < 4 ? 1 : d < 12 ? 2 : d < 32 ? 3 : d < 96 ? 4 : 5; }
            int r = 0;
            if (want) {
                double x = (t[j] - v.c[j]) / step[j], bestj = 1e300;
                int r0 = (int)std::lround(x);
                for (int cand : {r0, r0 - (r0 > 0) + (r0 < 0), 0}) {
                    double e = (x - cand) * step[j] / 16, J = WT[j] * n * e * e + lam * cost_residual(cm, j, act, left, cand);
                    if (J < bestj) { bestj = J; r = cand; }
                }
            }
            r = code_residual(c, cm, j, act, left, r);
            v.c[j] = std::clamp(v.c[j] + r * step[j], j ? -4080 : 0, 4080);
            left = r ? 2 : left;
        }
        q.color = to_rgb(v);
        polys.push_back(q);
        for (int k = 0; k < 3; k++) around[q.s[k]].push_back({v, (int)std::min<uint32_t>(root / 64 + 1, 4096)});
        if constexpr (std::is_same<C, Decoder>::value) if (c.bad()) return false;
    }
    return true;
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
    RowSums rs;
    Grid gr;
    Mesh m;
    struct Item { double key; uint32_t t, stamp; bool operator<(const Item& o) const { return key != o.key ? key < o.key : t > o.t; } };
    std::priority_queue<Item> heap;
    vector<uint32_t> gone;
    size_t count = 0;

    Fit(const Image& img, int g) : src(img), rs(img), gr(img.w, img.h, g), m(img.w, img.h, &rs) {}
    void push(uint32_t i) { if (m.alive(i) && m.cost[i] > 0) heap.push({m.cost[i], i, m.stamp[i]}); }
    // centroid of the squared colour error
    Pt split(uint32_t i) const {
        Polygon q = m.poly(i);
        PolySums s = rs.of(q);
        float r = (float)((double)s.s[0] / s.n), g = (float)((double)s.s[1] / s.n), b = (float)((double)s.s[2] / s.n);
        double sw = 0, sx = 0, sy = 0;
        spans(edges_of(q, gr.w, gr.h), 0, gr.h, [&](int y, int xl, int xr) {
            const Rgb* row = &src.px[(size_t)y * gr.w];
            double rw = 0;
            for (int x = xl; x <= xr; x++) {
                float dr = row[x].r - r, dg = row[x].g - g, db = row[x].b - b, d = dr * dr + dg * dg + db * db;
                rw += d; sx += (double)d * x;
            }
            sw += rw; sy += rw * y;
        });
        return sw > 0 ? gr.snap({(int)std::lround(sx / sw), (int)std::lround(sy / sw)}) : m.p[m.tri[i].v[0]];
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
            if (!m.insert(gone.back(), split(it.t), (int32_t)it.t)) continue;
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
    // move points by one or far cells while the error falls
    void relax(int far) {
        static const int D[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
        for (uint32_t v = 4; v < m.p.size(); v++) {
            if (!live(v)) continue;
            double was = m.total, low = was - 1e-6;
            Pt from = m.p[v], best = from;
            auto move = [&](Pt q) {
                const Tri& t = m.tri[m.at[v]];
                uint32_t near = t.v[0] == v ? t.v[1] : t.v[0];
                m.remove(v);
                bool ok = m.insert(v, q, m.at[near]);
                m.settle();
                return ok;
            };
            for (int z : {far, 1}) for (auto& d : D) {
                if (!z) break;
                Pt q = gr.snap({std::clamp(from.x + d[0] * gr.g * z, 0, gr.w - 1), std::clamp(from.y + d[1] * gr.g * z, 0, gr.h - 1)});
                if (q == from) continue;
                m.begin();
                if (move(q) && m.total < low) { low = m.total; best = q; }
                m.rollback(was);
                m.p[v] = from;
            }
            if (best != from) move(best);
        }
    }
    void tune(size_t n) {
        grow(n);
        int rounds = n > 100000 ? 0 : std::clamp(40000 / (int)std::max<size_t>(n, 1), 1, 8);
        for (int k = 0; k < rounds; k++) {
            relax(n > 20000 ? 0 : 12 - k);
            prune(n - (size_t)(n * 0.2 * (rounds - k) / rounds));
            grow(n);
        }
        if (rounds) relax(0);
    }
    vector<Pt> cells() const {
        vector<Pt> c;
        for (uint32_t v = 4; v < m.p.size(); v++) if (live(v)) c.push_back({(m.p[v].x + gr.g - 1) / gr.g, (m.p[v].y + gr.g - 1) / gr.g});
        return c;
    }
    // colour step that spends bits as well as another point would
    int step() const { return std::clamp((int)std::lround(8 * std::log2(std::sqrt(0.15 * m.total / std::max<size_t>(count, 1)) / 4 + 1e-9)), 0, MAX_STEP); }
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

struct Coded { vector<uint8_t> bytes; vector<Polygon> polys; size_t point_bytes = 0; };

Coded write_lpc(const Fit& f, int quant) {
    Coded r;
    Encoder e;
    vector<Pt> cells = f.cells();
    code_points(e, f.gr, cells);
    r.point_bytes = e.out.size();
    double d = base_step(quant) / 16.0;
    code_colours(e, build(f.gr, cells), f.gr.w, f.gr.h, quant, &f.rs, 0.09 * d * d, r.polys);
    e.finish();
    int w = f.gr.w - 1, h = f.gr.h - 1, lg = f.gr.g == 4 ? 2 : f.gr.g - 1;
    r.bytes = {'L', 'P', 'C', (uint8_t)(1 << 4 | lg), (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)h, (uint8_t)(h >> 8), (uint8_t)quant, 0, 0};
    r.bytes.insert(r.bytes.end(), e.out.begin(), e.out.end());
    uint16_t c = crc16(e.out.data(), e.out.size(), crc16(r.bytes.data(), HEADER - 2));
    r.bytes[HEADER - 2] = (uint8_t)c;
    r.bytes[HEADER - 1] = (uint8_t)(c >> 8);
    return r;
}

bool fits_format(const Image& img) {
    return img.w >= 2 && img.h >= 2 && img.w <= MAX_DIM && img.h <= MAX_DIM && img.size() <= (size_t)MAX_PIXELS;
}
int grid_for(const Image& img, size_t n) {
    double gap = std::sqrt((double)img.size() / std::max<size_t>(n, 1));
    return gap >= 64 ? 4 : gap >= 24 ? 2 : 1;
}
vector<uint8_t> finish(const Fit& f, int quant, Coded& c, Image* recon, LpcInfo* info) {
    if (recon) { *recon = Image(f.gr.w, f.gr.h); rasterize(*recon, c.polys); }
    if (info) *info = {(int)f.count, (int)c.polys.size(), f.gr.g, quant, c.point_bytes, c.bytes.size() - HEADER - c.point_bytes};
    return std::move(c.bytes);
}
}

vector<uint8_t> encode_lpc(const Image& img, const Params& p, Image* recon, LpcInfo* info) {
    if (!fits_format(img)) return {};
    size_t n = (size_t)std::max(p.points, 0);
    Fit f(img, grid_for(img, n));
    f.tune(n);
    Coded c = write_lpc(f, f.step());
    return finish(f, f.step(), c, recon, info);
}

vector<uint8_t> encode_lpc_size(const Image& img, const Params&, size_t max_bytes, Image* recon, LpcInfo* info) {
    if (!fits_format(img)) return {};
    size_t n = max_bytes * 8 / 22;
    auto rescale = [&](const Fit& f, size_t size) { return (size_t)(f.count * std::clamp((double)max_bytes / size, 0.3, 3.0)); };
    {
        Fit f(img, grid_for(img, n));
        for (int i = 0; i < 4; i++) {
            f.prune(n);
            f.grow(n);
            n = rescale(f, write_lpc(f, f.step()).bytes.size());
        }
    }
    Fit f(img, grid_for(img, n));
    f.tune(n);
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
            return finish(f, q, c, recon, info);
        }
        if (!f.count) return {};
        f.prune(f.count - f.count / 20 - 1);
    }
}

bool decode_lpc_mesh(const uint8_t* d, size_t n, int& w, int& h, vector<Polygon>& polys) {
    if (n < HEADER || memcmp(d, "LPC", 3) || d[3] >> 4 != 1 || (d[3] & 15) > 2 || d[8] > MAX_STEP) return false;
    if (crc16(d + HEADER, n - HEADER, crc16(d, HEADER - 2)) != (d[HEADER - 2] | d[HEADER - 1] << 8)) return false;
    w = (d[4] | d[5] << 8) + 1;
    h = (d[6] | d[7] << 8) + 1;
    if (w < 2 || h < 2 || w > MAX_DIM || h > MAX_DIM || (int64_t)w * h > MAX_PIXELS) return false;
    Decoder c(d + HEADER, n - HEADER);
    Grid gr(w, h, 1 << (d[3] & 15));
    vector<Pt> cells;
    return code_points(c, gr, cells) && code_colours(c, build(gr, cells), w, h, d[8], nullptr, 0, polys);
}
bool decode_lpc(const uint8_t* d, size_t n, Image& out) {
    int w, h;
    vector<Polygon> polys;
    if (!decode_lpc_mesh(d, n, w, h, polys)) return false;
    out = Image(w, h);
    rasterize(out, polys);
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
