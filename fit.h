// polygon fit with triangles and quads for --polys and .lpc
#pragma once
#include "raster.h"

#include <array>
#include <cmath>

namespace fit {
using std::vector;
constexpr uint32_t NONE = UINT32_MAX;
constexpr int LOOP = 12, PARTS = 16, SPAN = 3, WIDE = 4;
// a corner with a sine under SHARP costs up to THIN extra polygons
constexpr double SHARP = 0.1, THIN = 1;

// what a polygon costs with sums taken left of each edge so any polygon is a signed sum over its edges
struct Plain {
    struct Sum {
        int64_t s[5] = {0, 0, 0, 0, 0};
        Sum& operator+=(const Sum& o) { for (int c = 0; c < 5; c++) s[c] += o.s[c]; return *this; }
        Sum& operator-=(const Sum& o) { for (int c = 0; c < 5; c++) s[c] -= o.s[c]; return *this; }
        friend Sum operator+(Sum a, const Sum& b) { return a += b; }
        friend Sum operator-(Sum a, const Sum& b) { return a -= b; }
    };
    static constexpr bool RATE = false;
    const Image& src;
    RowSums rs;
    int w, h;
    explicit Plain(const Image& img) : src(img), rs(img), w(img.w), h(img.h) {}
    void add(Sum& r, int y, int c) const {
        const uint32_t* a = &rs.pre[((size_t)y * rs.pw + c) * 4];
        for (int k = 0; k < 4; k++) r.s[k] += a[k];
        r.s[4] += c;
    }
    double error(const Sum& a) const { return a.s[4] > 0 ? a.s[3] - ((double)a.s[0] * a.s[0] + (double)a.s[1] * a.s[1] + (double)a.s[2] * a.s[2]) / a.s[4] : 0; }
    // error of each pixel against the mean
    template <class F> void pixels(const Sum& a, const Polygon& q, F&& f) const {
        double d = (double)std::max<int64_t>(a.s[4], 1);
        float r = (float)(a.s[0] / d), g = (float)(a.s[1] / d), b = (float)(a.s[2] / d);
        spans(edges_of(q, w, h), 0, h, [&](int y, int xl, int xr) {
            const Rgb* row = &src.px[(size_t)y * w];
            for (int x = xl; x <= xr; x++) { float dr = row[x].r - r, dg = row[x].g - g, db = row[x].b - b; f(x, y, dr * dr + dg * dg + db * db); }
        });
    }
    Pt snap(Pt a, int) const { return a; }
    int top() const { return 0; }
    int unit() const { return 1; }
    double pay(Pt) const { return 0; }
};

// polygons around one hole and their replacement
struct Patch {
    uint32_t old[LOOP];
    int nold = 0, nout = 0;
    Polygon out[PARTS];
    double was = 0, now = 0;
    Pt x{};
    bool add = false;
    int grown() const { return nout - nold; }
    double gain() const { return was - now; }
};

struct Pick { double key; uint32_t v, id[WIDE]; int n; Pt x; int grown; bool add; };

template <class T> struct Mesh {
    using Sum = typename T::Sum;
    const T& on;
    int w, h;
    vector<Pt> p;
    vector<Polygon> q;
    vector<double> err, fee;
    vector<std::array<Sum, 4>> rim;   // sum along each edge
    vector<vector<uint32_t>> star;
    vector<uint32_t> free_q, free_p, bare;
    vector<uint8_t> dirty_q, dirty_p;
    vector<Pick> grown;
    int count = 0, wide = 2;
    bool thorough = false;   // search every neighbour again after each change
    double price = 0, odd = 0;   // of a polygon and of an edge that is not delaunay

    explicit Mesh(const T& on) : on(on), w(on.w), h(on.h) {
        p = {{0, 0}, {w - 1, 0}, {w - 1, h - 1}, {0, h - 1}};
        star.resize(4);
        dirty_p.assign(4, 1);
        Polygon a{};
        a.n = 4;
        for (uint32_t k = 0; k < 4; k++) a.s[k] = k;
        put(a);
    }
    // same fill rule as spans
    Sum edge(Pt u, Pt v) const {
        Sum r;
        if (u.y == v.y) return r;
        bool up = u.y > v.y;
        if (up) std::swap(u, v);
        int dy = v.y - u.y, dx = v.x - u.x, step = floor_div32(dx, dy), rem = dx - step * dy;
        int x = u.x, e = 0, y1 = v.y == h - 1 ? h : v.y;
        for (int y = u.y; y < y1; y++) {
            on.add(r, y, x + (e > 0 || x == w - 1));
            x += step; e += rem;
            if (e >= dy) { e -= dy; x++; }
        }
        return up ? Sum() - r : r;
    }
    Sum sums(const Polygon& a) const {
        Sum r;
        for (int k = 0; k < a.n; k++) r += edge(a.v[k], a.v[(k + 1) % a.n]);
        return r;
    }
    double total() const { double t = 0; for (size_t i = 0; i < q.size(); i++) if (q[i].n) t += err[i]; return t; }

    void put(Polygon a) {
        uint32_t i = (uint32_t)q.size();
        if (free_q.empty()) { q.push_back({}); err.push_back(0); fee.push_back(1); rim.push_back({}); dirty_q.push_back(1); }
        else { i = free_q.back(); free_q.pop_back(); }
        for (int k = 0; k < a.n; k++) { a.v[k] = p[a.s[k]]; star[a.s[k]].push_back(i); dirty_p[a.s[k]] = 1; }
        q[i] = a;
        Sum t;
        for (int k = 0; k < a.n; k++) t += rim[i][k] = edge(a.v[k], a.v[(k + 1) % a.n]);
        err[i] = on.error(t);
        fee[i] = toll(a.v, a.n);
        dirty_q[i] = 1;
        if (thorough) for (int k = 0; k < a.n; k++) for (uint32_t j : star[a.s[k]]) dirty_q[j] = 1;
        count++;
    }
    void drop(uint32_t i) {
        for (int k = 0; k < q[i].n; k++) {
            auto& s = star[q[i].s[k]];
            s.erase(std::find(s.begin(), s.end(), i));
            if (s.empty()) bare.push_back(q[i].s[k]);
            dirty_p[q[i].s[k]] = 1;
        }
        q[i].n = 0;
        dirty_q[i] = 1;
        free_q.push_back(i);
        count--;
    }
    void apply(const Patch& c) {
        for (int k = 0; k < c.nold; k++) drop(c.old[k]);
        uint32_t id = NONE;
        if (c.add) {
            if (free_p.empty()) { id = (uint32_t)p.size(); p.push_back({}); star.push_back({}); dirty_p.push_back(1); }
            else { id = free_p.back(); free_p.pop_back(); }
            p[id] = c.x;
        }
        for (int k = 0; k < c.nout; k++) {
            Polygon a = c.out[k];
            for (int t = 0; t < a.n; t++) if (a.s[t] == NONE) a.s[t] = id;
            put(a);
        }
        for (uint32_t v : bare) if (star[v].empty()) free_p.push_back(v);
        bare.clear();
    }

    // squared sine of the corner at b or 1 when it is wide and -1 when it turns back
    static double corner(Pt a, Pt b, Pt c) {
        int ux = b.x - a.x, uy = b.y - a.y, vx = c.x - b.x, vy = c.y - b.y;
        int t = ux * vy - uy * vx;
        if (t <= 0) return -1;
        if (ux * vx + uy * vy >= 0) return 1;
        return (double)t * t / ((double)(ux * ux + uy * uy) * (vx * vx + vy * vy));
    }
    // cost of one polygon in polygons from its sharpest corner
    static double fee_of(double worst) {
        if (worst < 0) return INFINITY;
        return worst < SHARP * SHARP ? 1 + (T::RATE ? THIN / 2 : THIN) * (1 - std::sqrt(worst) / SHARP) : 1;
    }
    double toll(const Pt* v, int n) const {
        double worst = 1;
        for (int k = 0; k < n; k++) worst = std::min(worst, corner(v[k], v[(k + 1) % n], v[(k + 2) % n]));
        return fee_of(worst);
    }
    bool on_side(Pt a, Pt b, Pt x) const {
        return (a.x == b.x && a.x == x.x && (x.x == 0 || x.x == w - 1) && std::min(a.y, b.y) < x.y && x.y < std::max(a.y, b.y)) ||
               (a.y == b.y && a.y == x.y && (x.y == 0 || x.y == h - 1) && std::min(a.x, b.x) < x.x && x.x < std::max(a.x, b.x));
    }

    // cheapest way to refill a hole by dynamic programming over its boundary
    struct Hole {
        const Mesh& f;
        double price;
        int m = 0;
        Pt b[LOOP * 2] = {};
        uint32_t id[LOOP * 2];
        Sum side[LOOP][LOOP];
        bool have[LOOP][LOOP];
        double cost[LOOP][LOOP * 2];
        int8_t cut[LOOP][LOOP * 2][2];
        Patch r;
        bool flat = false, ring = false;
        float bend[LOOP][SPAN + 1][SPAN];
        Hole(const Mesh& f) : f(f), price(f.price) {}

        const Sum& at(int i, int j) {
            i %= m; j %= m;
            if (!have[i][j]) {
                have[i][j] = have[j][i] = true;
                side[i][j] = f.edge(b[i], b[j]);
                side[j][i] = Sum() - side[i][j];
            }
            return side[i][j];
        }
        bool open(const uint32_t* old, int n, uint32_t gone) {
            if (n > LOOP) return false;
            r.nold = n; r.was = gone == NONE ? 0 : f.on.pay(f.p[gone]);
            struct E { uint32_t u, v, q; int k; } e[LOOP * 4];
            int ne = 0, nin = 0;
            uint32_t in[LOOP * 4][2];
            for (int k = 0; k < n; k++) {
                r.old[k] = old[k];
                const Polygon& a = f.q[old[k]];
                r.was += f.err[old[k]] + price * f.fee[old[k]];
                for (int t = 0; t < a.n; t++) {
                    E x{a.s[t], a.s[(t + 1) % a.n], old[k], t};
                    int j = 0;
                    while (j < ne && !(e[j].u == x.v && e[j].v == x.u)) j++;
                    if (j < ne) { if (T::RATE && x.u != gone && x.v != gone) { in[nin][0] = x.u; in[nin++][1] = x.v; } e[j] = e[--ne]; }
                    else e[ne++] = x;
                }
            }
            m = 0;
            uint32_t s = e[0].u == gone ? e[0].v : e[0].u, v = s;
            int used = 0;
            const Sum* known[LOOP] = {};
            do {
                int j = 0;
                while (j < ne && e[j].u != v) j++;
                if (j == ne || used == ne) return false;
                if (v != gone) {
                    if (m == LOOP) return false;
                    id[m] = v; b[m] = f.p[v];
                    if (e[j].v != gone) known[m] = &f.rim[e[j].q][e[j].k];
                    m++;
                }
                v = e[j].v;
                used++;
            } while (v != s);
            if (used != ne || m < 3) return false;
            for (int k = 0; k < m; k++) { b[m + k] = b[k]; id[m + k] = id[k]; }
            for (int i = 0; i < m; i++) std::fill(have[i], have[i] + m, false);
            for (int i = 0; i < m; i++) if (known[i]) {
                int j = (i + 1) % m;
                have[i][j] = have[j][i] = true;
                side[i][j] = *known[i];
                side[j][i] = Sum() - *known[i];
            }
            for (int k = 0; k < nin; k++) {
                int a = (int)(std::find(id, id + m, in[k][0]) - id), c = (int)(std::find(id, id + m, in[k][1]) - id);
                if (a < m && c < m) r.was += bent(a, c);
            }
            return true;
        }
        // price of a chord that no empty circle passes through
        double bent(int i, int j) const {
            if (!T::RATE) return 0;
            Pt u = b[i], v = b[j];
            double low[2] = {INFINITY, INFINITY};
            for (int k = 0; k < m; k++) {
                if (k == i % m || k == j % m) continue;
                double c = (double)cross(b[k], u, v), d = (double)(u.x - b[k].x) * (v.x - b[k].x) + (double)(u.y - b[k].y) * (v.y - b[k].y);
                if (c) low[c < 0] = std::min(low[c < 0], d / std::fabs(c));
            }
            return low[0] + low[1] < 0 ? f.odd : 0;
        }
        void intervals(int most, bool cyclic) {
            for (int i = 0; i < m; i++) cost[i][i + 1] = 0;
            for (int len = 2; len <= most; len++) for (int i = 0; i < (cyclic ? m : m - len); i++) {
                int j = i + len;
                double best = INFINITY;
                for (int k = i + 1; k < j; k++) {
                    double left = cost[i][k], first = corner(b[j], b[i], b[k]);
                    if (first < 0 || left + price >= best) continue;
                    double rest = left + at_cost(k, j) + price;
                    if (rest < best && (rest += price * (fee_of(std::min({first, corner(b[i], b[k], b[j]), corner(b[k], b[j], b[i])})) - 1)) < best) {
                        double c = rest + f.on.error(at(i, k) + at(k, j) + at(j, i));
                        if (c < best) { best = c; cut[i][j][0] = (int8_t)k; cut[i][j][1] = -1; }
                    }
                    for (int l = k + 1; l < j; l++) {
                        double rest = left + at_cost(k, l) + at_cost(l, j) + price;
                        if (rest >= best) continue;
                        double worst = std::min(first, corner(b[i], b[k], b[l]));
                        if (worst < 0) continue;
                        worst = std::min({worst, corner(b[k], b[l], b[j]), corner(b[l], b[j], b[i])});
                        if ((rest += price * (fee_of(worst) - 1)) >= best) continue;
                        double c = rest + f.on.error(at(i, k) + at(k, l) + at(l, j) + at(j, i));
                        if (c < best) { best = c; cut[i][j][0] = (int8_t)k; cut[i][j][1] = (int8_t)l; }
                    }
                }
                cost[i][j] = best < INFINITY && len < m - 1 ? best + bent(i, j) : best;
            }
        }
        double at_cost(int i, int j) const { return i >= m ? cost[i - m][j - m] : cost[i][j]; }
        void emit(std::initializer_list<uint32_t> v) {
            Polygon& a = r.out[r.nout++];
            a = {};
            for (uint32_t s : v) a.s[a.n++] = s;
        }
        void collect(int i, int j) {
            if (i >= m) { i -= m; j -= m; }
            if (j - i < 2) return;
            int k = cut[i][j][0], l = cut[i][j][1];
            if (l < 0) { emit({id[i], id[k], id[j]}); collect(i, k); collect(k, j); }
            else { emit({id[i], id[k], id[l], id[j]}); collect(i, k); collect(k, l); collect(l, j); }
        }
        // without a new point
        double fill(bool build) {
            if (!flat) { intervals(m - 1, false); flat = true; }
            r.now = cost[0][m - 1];
            r.add = false;
            if (build && r.now < INFINITY) { r.nout = 0; collect(0, m - 1); }
            return r.now;
        }
        // cheapest way round the boundary in steps
        double cover(const double (&step)[LOOP][SPAN + 1], int8_t* path, int* start = nullptr) const {
            double best = INFINITY, d[LOOP * 2];
            int8_t from[LOOP * 2];
            for (int s0 = 0; s0 < SPAN && s0 < m; s0++) {
                d[0] = 0;
                for (int i = 1; i <= m; i++) {
                    d[i] = INFINITY;
                    for (int len = 1; len <= SPAN && len <= i && len < m; len++) {
                        double c = d[i - len] + step[(s0 + i - len) % m][len];
                        if (c < d[i]) { d[i] = c; from[i] = (int8_t)len; }
                    }
                }
                if (d[m] < best) { best = d[m]; if (path) { *start = s0; std::copy(from, from + m + 1, path); } }
            }
            return best;
        }
        // with a new point at x unless that surely costs limit
        double fill(Pt x, bool build, double limit = INFINITY) {
            if (!ring) { intervals(std::min(SPAN, m - 1), true); ring = true;
                for (int i = 0; i < m; i++) for (int len = 2; len <= std::min(SPAN, m - 1); len++) for (int k = 1; k < len; k++) bend[i][len][k] = (float)corner(b[i], b[i + k], b[i + len]);
            }
            Sum s[LOOP];
            bool got[LOOP] = {};
            auto ray = [&](int i) -> const Sum& { if (!got[i]) { got[i] = true; s[i] = f.edge(x, b[i]); } return s[i]; };
            double step[LOOP][SPAN + 1], fee[LOOP][SPAN + 1][SPAN];
            int8_t mid[LOOP][SPAN + 1];
            int most = std::min(SPAN, m - 1);
            // squared sines at x and at both ends of a chord as in corner
            float turn[SPAN + 1][LOOP], head[SPAN + 1][LOOP], tail[SPAN + 1][LOOP];
            int vx[LOOP + SPAN], vy[LOOP + SPAN];
            float vv[LOOP + SPAN];
            int wide = (m + 3) & ~3;
            for (int i = 0; i < wide + SPAN; i++) { vx[i] = b[i].x - x.x; vy[i] = b[i].y - x.y; vv[i] = (float)(vx[i] * vx[i] + vy[i] * vy[i]); }
            for (int len = 1; len <= most; len++) for (int i = 0; i < wide; i++) {
                int c = vx[i] * vy[i + len] - vy[i] * vx[i + len], d = vx[i] * vx[i + len] + vy[i] * vy[i + len];
                float cc = (float)c * (float)c, e = vv[i] + vv[i + len] - 2 * (float)d, bad = c > 0 ? 1.f : -1.f, dot = (float)d;
                float t = cc / (vv[i] * vv[i + len]), a = cc / (vv[i] * e), z = cc / (vv[i + len] * e);
                turn[len][i] = c <= 0 ? bad : dot <= 0 ? 1.f : t;
                head[len][i] = c <= 0 ? bad : dot >= vv[i] ? 1.f : a;
                tail[len][i] = c <= 0 ? bad : dot >= vv[i + len] ? 1.f : z;
            }
            // prices alone first
            for (int len = 1; len <= most; len++) for (int i = 0; i < m; i++) {
                int j = i + len;
                double& low = step[i][len] = INFINITY;
                if (len == 1 && f.on_side(b[i], b[j], x)) { low = 0; fee[i][len][0] = -1; continue; }
                for (int k = 0; k < len; k++) {
                    fee[i][len][k] = INFINITY;
                    if (turn[len][i] < 0) continue;
                    double rest = k ? cost[i][i + k] + at_cost(i + k, j) : cost[i][j];
                    if (!(rest < INFINITY)) continue;
                    double worst = k ? std::min({turn[len][i], head[k][i], bend[i][len][k], tail[len - k][(i + k) % m]}) : std::min({turn[len][i], head[len][i], tail[len][i]});
                    if (worst < 0) continue;
                    low = std::min(low, fee[i][len][k] = rest + price * fee_of(worst));
                }
            }
            if (cover(step, nullptr) + f.on.pay(x) >= limit) return INFINITY;
            for (int len = 1; len <= most; len++) for (int i = 0; i < m; i++) {
                int j = i + len;
                if (fee[i][len][0] < 0) { mid[i][len] = -2; continue; }
                mid[i][len] = -1;
                double low = INFINITY;
                for (int k = i; k < j; k++) {
                    double rest = fee[i][len][k - i];
                    if (rest >= low) continue;
                    double e = rest + f.on.error(k == i ? ray(i) + at(i, j) - ray(j % m) : ray(i) + at(i, k) + at(k, j) - ray(j % m));
                    if (e < low) { low = e; mid[i][len] = (int8_t)(k == i ? -1 : k - i); }
                }
                step[i][len] = low;
            }
            int8_t path[LOOP * 2];
            int start = 0;
            double best = cover(step, path, &start);
            r.now = best += f.on.pay(x);
            r.add = true;
            r.x = x;
            if (!build || best == INFINITY) return best;
            r.nout = 0;
            for (int i = m; i > 0;) {
                int len = path[i], a = (start + i - len) % m, j = a + len, c = mid[a][len];
                if (c == -1) { emit({NONE, id[a], id[j]}); collect(a, j); }
                else if (c > 0) { emit({NONE, id[a], id[a + c], id[j]}); collect(a, a + c); collect(a + c, j); }
                i -= len;
            }
            return best;
        }
        // pattern search from coarse to fine
        Pt search(Pt x, int reach, double& best) {
            static const int D[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}};
            best = fill(x, false);
            Pt last{};
            int unit = f.on.unit();
            reach = std::max(1, reach / unit);
            for (int z = reach; z > 0; z /= 2) for (int turn = 0; turn < 4; turn++) {
                Pt c = x;
                if (!turn) last = {-MAX_DIM, 0};
                for (auto& t : D) {
                    Pt y = f.on.snap({std::clamp(x.x + t[0] * z * unit, 0, f.w - 1), std::clamp(x.y + t[1] * z * unit, 0, f.h - 1)}, 0);
                    if (y == x || std::max(std::abs(y.x - last.x), std::abs(y.y - last.y)) <= z * unit) continue;
                    double e = fill(y, false, best);
                    if (e < best) { best = e; c = y; }
                }
                if (c == x) break;
                last = x;
                x = c;
            }
            // cheaper places close by
            Pt from = x;
            for (int l = 1; l <= f.on.top(); l++) {
                Pt y = f.on.snap(from, l);
                double e = y == x ? INFINITY : fill(y, false, best);
                if (e < best) { best = e; x = y; }
            }
            return x;
        }
    };

    uint32_t across(uint32_t i, int k) const {
        uint32_t u = q[i].s[k], v = q[i].s[(k + 1) % q[i].n];
        for (uint32_t j : star[u]) if (j != i) for (int t = 0; t < q[j].n; t++) if (q[j].s[t] == v) return j;
        return NONE;
    }
    Pt centre(const uint32_t* id, int n) const {
        Sum s;
        for (int k = 0; k < n; k++) s += sums(q[id[k]]);
        double sw = 0, sx = 0, sy = 0;
        for (int k = 0; k < n; k++) {
            int row = -1;
            double rw = 0;
            on.pixels(s, q[id[k]], [&](int x, int y, float e) {
                if (y != row) { sw += rw; sy += rw * row; rw = 0; row = y; }
                rw += e; sx += (double)e * x;
            });
            sw += rw; sy += rw * row;
        }
        return sw > 0 ? on.snap({(int)std::lround(sx / sw), (int)std::lround(sy / sw)}, 0) : q[id[0]].v[0];
    }
    int reach(const uint32_t* id, int n) const {
        double a = 0;
        for (int k = 0; k < n; k++) a += (double)signed_area2(q[id[k]].v, q[id[k]].n) / 2;
        return std::max(1, (int)(std::sqrt(a / n) / 4));
    }

    // key of a split without a search
    double probe(const Pick& best, const uint32_t* id, int n) const {
        Hole o(*this);
        if (!o.open(id, n, NONE)) return 0;
        double top = 0;
        auto rate = [&](double now, double pay) {
            if (now == INFINITY) return;
            int g = o.r.grown();
            if (g > 0) top = std::max(top, (o.r.gain() + g * price + pay) / g);
        };
        if (best.add) rate(o.fill(best.x, true), on.pay(best.x));
        else rate(o.fill(true), 0);
        return top;
    }
    void try_split(Pick& best, const uint32_t* id, int n) const {
        Hole o(*this);
        if (!o.open(id, n, NONE)) return;
        double e;
        int far = reach(id, n);
        Pt x = n > 1 && best.add ? o.search(best.x, std::max(1, far / 2), e) : o.search(centre(id, n), far, e);
        for (int add = 0; add < 2; add++) {
            if ((add ? o.fill(x, true) : o.fill(true)) == INFINITY) continue;
            int g = o.r.grown();
            if (g <= 0) continue;
            double key = (o.r.gain() + g * price + (add ? on.pay(x) : 0)) / g;
            if (key > std::max(best.key, 1e-6)) { best = {key, NONE, {}, n, x, g, add == 1}; std::copy(id, id + n, best.id); }
        }
    }
    // best split near polygon i with neighbours added while they help
    Pick grow_at(uint32_t i) const {
        Pick best{0, NONE, {i}, 1, {}, 0, false};
        try_split(best, &i, 1);
        uint32_t id[WIDE] = {i};
        for (int n = 1; n < wide; n++) {
            double high = 0;
            uint32_t pick = NONE;
            for (int j = 0; j < n; j++) for (int k = 0; k < q[id[j]].n; k++) {
                uint32_t o = across(id[j], k);
                if (o == NONE || std::find(id, id + n, o) != id + n) continue;
                if (n == 1 && !(err[o] < err[i] || (err[o] == err[i] && o > i))) continue;
                id[n] = o;
                if (thorough) { try_split(best, id, n + 1); continue; }
                double t = probe(best, id, n + 1);
                if (t > high) { high = t; pick = o; }
            }
            if (pick != NONE) { id[n] = pick; try_split(best, id, n + 1); }
            if (best.n <= n) break;
            std::copy(best.id, best.id + best.n, id);
        }
        return best;
    }
    // cheapest loss per polygon saved
    Pick shrink_at(uint32_t v) const {
        Pick best{-INFINITY, v, {}, 0, {}, 0, false};
        if (v < 4 || star[v].empty()) return best;
        Hole o(*this);
        if (!o.open(star[v].data(), (int)star[v].size(), v) || o.fill(true) == INFINITY || o.r.grown() >= 0) return best;
        int g = o.r.grown();
        best.key = (o.r.gain() + g * price) / -g;
        best.grown = g;
        return best;
    }
    Pick move_at(uint32_t v, bool far) const {
        Pick best{0, v, {}, 0, {}, 0, true};
        if (v < 4 || star[v].empty()) return best;
        Hole o(*this);
        int n = (int)star[v].size();
        if (!o.open(star[v].data(), n, v)) return best;
        double e;
        best.x = o.search(p[v], far ? reach(star[v].data(), n) : 1, e);
        if (e == INFINITY) return best;
        o.fill(best.x, true);
        best.key = o.r.gain();
        best.grown = o.r.grown();
        return best;
    }
    // best first and no polygon twice so order never depends on threads
    int commit(vector<Pick>& c, int room, int most) {
        std::sort(c.begin(), c.end(), [](const Pick& a, const Pick& b) { return a.key != b.key ? a.key > b.key : a.v != b.v ? a.v < b.v : std::lexicographical_compare(a.id, a.id + a.n, b.id, b.id + b.n); });
        vector<uint8_t> busy(q.size(), 0);
        vector<Pick> take;
        for (const Pick& a : c) {
            if ((int)take.size() == most) break;
            if (a.grown > room) continue;
            const uint32_t* id = a.v != NONE ? star[a.v].data() : a.id;
            int n = a.v != NONE ? (int)star[a.v].size() : a.n;
            if (std::any_of(id, id + n, [&](uint32_t i) { return busy[i]; })) continue;
            for (int k = 0; k < n; k++) busy[id[k]] = 1;
            room -= a.grown;
            take.push_back(a);
        }
        vector<Patch> r(take.size());
        parallel_for((int)take.size(), [&](int b, int e) {
            for (int i = b; i < e; i++) {
                const Pick& a = take[i];
                Hole o(*this);
                if (a.v != NONE) o.open(star[a.v].data(), (int)star[a.v].size(), a.v);
                else o.open(a.id, a.n, NONE);
                if (a.add) o.fill(a.x, true); else o.fill(true);
                r[i] = o.r;
            }
        });
        for (auto& a : r) apply(a);
        return (int)take.size();
    }

    void grow(int goal) {
        vector<Pick>& all = grown;
        bool fresh = thorough;
        if (thorough) std::fill(dirty_q.begin(), dirty_q.end(), 1);
        while (count < goal) {
            all.resize(q.size());
            vector<uint32_t> todo;
            for (uint32_t i = 0; i < q.size(); i++) {
                if (!q[i].n) { all[i].key = 0; continue; }
                if (dirty_q[i] || std::any_of(all[i].id, all[i].id + all[i].n, [&](uint32_t j) { return dirty_q[j]; })) todo.push_back(i);
            }
            std::fill(dirty_q.begin(), dirty_q.end(), 0);
            parallel_for((int)todo.size(), [&](int b, int e) { for (int i = b; i < e; i++) all[todo[i]] = grow_at(todo[i]); });
            vector<Pick> c;
            for (auto& a : all) if (a.key > 0) c.push_back(a);
            int most = std::min((goal - count) / 2 + 1, count * 3 / (thorough ? 20 : 10) + 1);
            if (commit(c, goal - count, most)) { fresh = thorough; continue; }
            // keys kept from before a new price may have missed some
            if (fresh) break;
            std::fill(dirty_q.begin(), dirty_q.end(), 1);
            fresh = true;
        }
    }
    void shrink(int goal) {
        vector<Pick> all;
        std::fill(dirty_p.begin(), dirty_p.end(), 1);
        while (count > goal) {
            all.resize(p.size());
            vector<uint32_t> todo;
            for (uint32_t v = 0; v < p.size(); v++) if (dirty_p[v]) { dirty_p[v] = 0; todo.push_back(v); }
            parallel_for((int)todo.size(), [&](int b, int e) { for (int i = b; i < e; i++) all[todo[i]] = shrink_at(todo[i]); });
            vector<Pick> c;
            for (auto& a : all) if (a.key > -INFINITY && !star[a.v].empty()) c.push_back(a);
            if (!commit(c, 0, (count - goal) / 4 + 1)) break;
        }
    }
    void move(int goal, int sweeps, bool far) {
        std::fill(dirty_p.begin(), dirty_p.end(), 1);
        for (int r = 0; r < sweeps; r++) {
            // points of one class share no polygon
            vector<int> colour(p.size(), -1);
            vector<vector<uint32_t>> cls;
            for (uint32_t v = 0; v < p.size(); v++) {
                if (star[v].empty()) continue;
                uint64_t used = 0;
                for (uint32_t i : star[v]) for (int k = 0; k < q[i].n; k++) if (colour[q[i].s[k]] >= 0) used |= 1ull << std::min(colour[q[i].s[k]], 63);
                int c = 0;
                while (c < 63 && (used >> c & 1)) c++;
                colour[v] = c;
                if ((size_t)c >= cls.size()) cls.resize(c + 1);
                cls[c].push_back(v);
            }
            int moved = 0;
            for (auto& g : cls) {
                vector<uint32_t> todo;
                for (uint32_t v : g) if (dirty_p[v]) { dirty_p[v] = 0; todo.push_back(v); }
                vector<Pick> best(todo.size()), c;
                parallel_for((int)todo.size(), [&](int b, int e) { for (int i = b; i < e; i++) best[i] = move_at(todo[i], far); });
                for (auto& a : best) if (a.key > 1e-6) c.push_back(a);
                moved += commit(c, goal - count, INT32_MAX);
            }
            if (!moved) break;
        }
    }
};
}
