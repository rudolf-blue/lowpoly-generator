#include "raster.h"

#include <cmath>

using std::vector;

namespace {
constexpr uint32_t NONE = UINT32_MAX;
constexpr int LOOP = 12, PARTS = 16;
double KN(const char* n, double d) { const char* s = getenv(n); return s ? atof(s) : d; }

// pixel sums left of an edge so any polygon is a signed sum over its edges
struct Sum {
    int64_t s[5] = {0, 0, 0, 0, 0};
    Sum& operator+=(const Sum& o) { for (int c = 0; c < 5; c++) s[c] += o.s[c]; return *this; }
    Sum& operator-=(const Sum& o) { for (int c = 0; c < 5; c++) s[c] -= o.s[c]; return *this; }
    friend Sum operator+(Sum a, const Sum& b) { return a += b; }
    friend Sum operator-(Sum a, const Sum& b) { return a -= b; }
    double sse() const { return s[4] > 0 ? s[3] - ((double)s[0] * s[0] + (double)s[1] * s[1] + (double)s[2] * s[2]) / s[4] : 0; }
};

// polygons around one hole and their replacement
struct Patch {
    uint32_t old[LOOP], drop = NONE;
    int nold = 0, nout = 0;
    Polygon out[PARTS];
    double was = 0, now = 0;
    Pt x{};
    bool add = false;
    int grown() const { return nout - nold; }
    double gain() const { return was - now; }
};

struct Pick { double key; uint32_t v, id[5]; int n = 0; Pt x; int grown; bool add; };

struct Fit {
    const Image& src;
    RowSums rs;
    int w, h;
    double sharp = KN("SHARP", 0.1), thin = KN("THIN", 2);
    vector<Pt> p;
    vector<Polygon> q;
    vector<double> err, fee;
    vector<vector<uint32_t>> star;
    vector<uint32_t> free_q, free_p;
    vector<uint8_t> dirty_q, dirty_p;
    int count = 0;
    double price = 0;

    explicit Fit(const Image& img) : src(img), rs(img), w(img.w), h(img.h) {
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
        const uint32_t* row = &rs.pre[(size_t)u.y * rs.pw * 4];
        for (int y = u.y; y < y1; y++, row += rs.pw * 4) {
            int c = x + (e > 0 || x == w - 1);
            const uint32_t* a = row + (size_t)c * 4;
            for (int k = 0; k < 4; k++) r.s[k] += a[k];
            r.s[4] += c;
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
        if (free_q.empty()) { q.push_back({}); err.push_back(0); fee.push_back(1); dirty_q.push_back(1); }
        else { i = free_q.back(); free_q.pop_back(); }
        for (int k = 0; k < a.n; k++) { a.v[k] = p[a.s[k]]; star[a.s[k]].push_back(i); dirty_p[a.s[k]] = 1; }
        q[i] = a;
        err[i] = sums(a).sse();
        fee[i] = toll(a.v, a.n);
        dirty_q[i] = 1;
        for (int k = 0; k < a.n; k++) for (uint32_t j : star[a.s[k]]) dirty_q[j] = 1;
        count++;
    }
    void drop(uint32_t i) {
        for (int k = 0; k < q[i].n; k++) {
            auto& s = star[q[i].s[k]];
            s.erase(std::find(s.begin(), s.end(), i));
            dirty_p[q[i].s[k]] = 1;
        }
        q[i].n = 0;
        free_q.push_back(i);
        count--;
    }
    void apply(const Patch& c) {
        for (int k = 0; k < c.nold; k++) drop(c.old[k]);
        if (c.drop != NONE) free_p.push_back(c.drop);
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
    }

    // price of one polygon where thin corners cost up to thin more
    double toll(const Pt* v, int n) const {
        double worst = 1;
        for (int k = 0; k < n; k++) {
            Pt a = v[k], b = v[(k + 1) % n], c = v[(k + 2) % n];
            double t = (double)cross(a, b, c);
            if (t <= 0) return INFINITY;
            double ux = b.x - a.x, uy = b.y - a.y, vx = c.x - b.x, vy = c.y - b.y;
            if (ux * vx + uy * vy < 0) worst = std::min(worst, t * t / ((ux * ux + uy * uy) * (vx * vx + vy * vy)));
        }
        return worst < sharp * sharp ? 1 + thin * (1 - std::sqrt(worst) / sharp) : 1;
    }
    bool on_side(Pt a, Pt b, Pt x) const {
        return (a.x == b.x && a.x == x.x && (x.x == 0 || x.x == w - 1) && std::min(a.y, b.y) < x.y && x.y < std::max(a.y, b.y)) ||
               (a.y == b.y && a.y == x.y && (x.y == 0 || x.y == h - 1) && std::min(a.x, b.x) < x.x && x.x < std::max(a.x, b.x));
    }

    // cheapest way to refill a hole by dynamic programming over its boundary
    struct Hole {
        const Fit& f;
        double price;
        int m = 0;
        Pt b[LOOP * 2];
        uint32_t id[LOOP * 2];
        Sum side[LOOP][LOOP];
        bool have[LOOP][LOOP];
        double cost[LOOP][LOOP * 2];
        int8_t cut[LOOP][LOOP * 2][2];
        Patch r;
        bool solved = false;
        Hole(const Fit& f) : f(f), price(f.price) {}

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
            r.nold = n; r.drop = gone; r.was = 0;
            struct E { uint32_t u, v; } e[LOOP * 4];
            int ne = 0;
            for (int k = 0; k < n; k++) {
                r.old[k] = old[k];
                const Polygon& a = f.q[old[k]];
                r.was += f.err[old[k]] + price * f.fee[old[k]];
                for (int t = 0; t < a.n; t++) {
                    E x{a.s[t], a.s[(t + 1) % a.n]};
                    int j = 0;
                    while (j < ne && !(e[j].u == x.v && e[j].v == x.u)) j++;
                    if (j < ne) e[j] = e[--ne]; else e[ne++] = x;
                }
            }
            m = 0;
            uint32_t s = e[0].u == gone ? e[0].v : e[0].u, v = s;
            int used = 0;
            do {
                int j = 0;
                while (j < ne && e[j].u != v) j++;
                if (j == ne || used == ne) return false;
                if (v != gone) {
                    if (m == LOOP) return false;
                    id[m] = v; b[m++] = f.p[v];
                }
                v = e[j].v;
                used++;
            } while (v != s);
            if (used != ne || m < 3) return false;
            for (int k = 0; k < m; k++) { b[m + k] = b[k]; id[m + k] = id[k]; }
            for (int i = 0; i < m; i++) std::fill(have[i], have[i] + m, false);
            return true;
        }
        void intervals(bool cyclic) {
            for (int i = 0; i < m; i++) cost[i][i + 1] = 0;
            for (int len = 2; len < m; len++) for (int i = 0; i < (cyclic ? m : m - len); i++) {
                int j = i + len;
                double best = INFINITY;
                for (int k = i + 1; k < j; k++) {
                    double left = cost[i][k], right = at_cost(k, j);
                    Pt t[4] = {b[i], b[k], b[j]};
                    double rest = left + right + price;
                    if (rest < best && (rest += price * (f.toll(t, 3) - 1)) < best) {
                        double c = rest + (at(i, k) + at(k, j) + at(j, i)).sse();
                        if (c < best) { best = c; cut[i][j][0] = (int8_t)k; cut[i][j][1] = -1; }
                    }
                    for (int l = k + 1; l < j; l++) {
                        double rest = left + at_cost(k, l) + at_cost(l, j) + price;
                        Pt z[4] = {b[i], b[k], b[l], b[j]};
                        if (rest >= best || (rest += price * (f.toll(z, 4) - 1)) >= best) continue;
                        double c = rest + (at(i, k) + at(k, l) + at(l, j) + at(j, i)).sse();
                        if (c < best) { best = c; cut[i][j][0] = (int8_t)k; cut[i][j][1] = (int8_t)l; }
                    }
                }
                cost[i][j] = best;
            }
            solved = cyclic;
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
            if (!solved) intervals(false);
            r.now = cost[0][m - 1];
            r.add = false;
            if (build && r.now < INFINITY) { r.nout = 0; collect(0, m - 1); }
            return r.now;
        }
        // with a new point at x
        double fill(Pt x, bool build) {
            static constexpr int SPAN = 3;
            if (!solved) intervals(true);
            Sum s[LOOP];
            for (int i = 0; i < m; i++) s[i] = f.edge(x, b[i]);
            double step[LOOP][SPAN + 1];
            int8_t mid[LOOP][SPAN + 1];
            for (int len = 1; len <= SPAN && len < m; len++) for (int i = 0; i < m; i++) {
                int j = i + len;
                step[i][len] = INFINITY;
                mid[i][len] = -1;
                if (len == 1 && f.on_side(b[i], b[j], x)) { step[i][len] = 0; mid[i][len] = -2; continue; }
                Pt t[4] = {x, b[i], b[j]};
                double fee = cost[i][j] < INFINITY ? f.toll(t, 3) : INFINITY;
                if (fee < INFINITY) step[i][len] = cost[i][j] + price * fee + (s[i] + at(i, j) - s[j % m]).sse();
                for (int k = i + 1; k < j; k++) {
                    double rest = cost[i][k] + at_cost(k, j) + price;
                    Pt z[4] = {x, b[i], b[k], b[j]};
                    if (rest >= step[i][len] || (rest += price * (f.toll(z, 4) - 1)) >= step[i][len]) continue;
                    double e = rest + (s[i] + at(i, k) + at(k, j) - s[j % m]).sse();
                    if (e < step[i][len]) { step[i][len] = e; mid[i][len] = (int8_t)(k - i); }
                }
            }
            double best = INFINITY, d[LOOP * 2];
            int8_t from[LOOP * 2], path[LOOP * 2];
            int start = 0;
            for (int s0 = 0; s0 < SPAN && s0 < m; s0++) {
                d[0] = 0;
                for (int i = 1; i <= m; i++) {
                    d[i] = INFINITY;
                    for (int len = 1; len <= SPAN && len <= i && len < m; len++) {
                        double c = d[i - len] + step[(s0 + i - len) % m][len];
                        if (c < d[i]) { d[i] = c; from[i] = (int8_t)len; }
                    }
                }
                if (d[m] < best) { best = d[m]; start = s0; std::copy(from, from + m + 1, path); }
            }
            r.now = best;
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
            for (int z = reach; z > 0; z /= 2) for (int turn = 0; turn < 4; turn++) {
                Pt c = x;
                for (auto& t : D) {
                    Pt y{std::clamp(x.x + t[0] * z, 0, f.w - 1), std::clamp(x.y + t[1] * z, 0, f.h - 1)};
                    if (y == x) continue;
                    double e = fill(y, false);
                    if (e < best) { best = e; c = y; }
                }
                if (c == x) break;
                x = c;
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
        double sw = 0, sx = 0, sy = 0, d = (double)std::max<int64_t>(s.s[4], 1);
        float r = (float)(s.s[0] / d), g = (float)(s.s[1] / d), b = (float)(s.s[2] / d);
        for (int k = 0; k < n; k++) spans(edges_of(q[id[k]], w, h), 0, h, [&](int y, int xl, int xr) {
            const Rgb* row = &src.px[(size_t)y * w];
            double rw = 0;
            for (int x = xl; x <= xr; x++) {
                float dr = row[x].r - r, dg = row[x].g - g, db = row[x].b - b, e = dr * dr + dg * dg + db * db;
                rw += e; sx += (double)e * x;
            }
            sw += rw; sy += rw * y;
        });
        return sw > 0 ? Pt{(int)std::lround(sx / sw), (int)std::lround(sy / sw)} : q[id[0]].v[0];
    }
    int reach(const uint32_t* id, int n) const {
        double a = 0;
        for (int k = 0; k < n; k++) a += (double)signed_area2(q[id[k]].v, q[id[k]].n) / 2;
        return std::max(1, (int)(std::sqrt(a / n) * REACH));
    }
    double REACH = KN("REACH", 0.25);

    void try_split(Pick& best, const uint32_t* id, int n) const {
        Hole o(*this);
        if (!o.open(id, n, NONE)) return;
        double e;
        static const int WARM = (int)KN("WARM", 1);
        bool warm = WARM && n > WARM && best.add;
        Pt x = o.search(warm ? best.x : centre(id, n), warm ? std::max(1, reach(id, n) / 2) : reach(id, n), e);
        for (int add = 0; add < 2; add++) {
            if ((add ? o.fill(x, true) : o.fill(true)) == INFINITY) continue;
            int g = o.r.grown();
            double less = o.r.gain() + g * price;
            if (less <= 1e-6 || (!g && o.r.gain() <= 1e-6)) continue;
            double key = g > 0 ? less / g : 1e30;
            if (key > best.key) { best = {key, NONE, {}, n, x, g, add == 1}; std::copy(id, id + n, best.id); }
        }
    }
    // best split near polygon i with neighbours added while they help
    Pick grow_at(uint32_t i) const {
        static const int WIDE = (int)KN("WIDE", 4);
        Pick best{0, NONE, {i}, 1, {}, 0, false};
        try_split(best, &i, 1);
        uint32_t id[5] = {i};
        for (int n = 1; n < WIDE; n++) {
            for (int j = 0; j < n; j++) for (int k = 0; k < q[id[j]].n; k++) {
                uint32_t o = across(id[j], k);
                if (o == NONE || std::find(id, id + n, o) != id + n) continue;
                if (n == 1 && !(err[o] < err[i] || (err[o] == err[i] && o > i))) continue;
                id[n] = o;
                try_split(best, id, n + 1);
            }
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
    Pick move_at(uint32_t v, int far) const {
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
        vector<Pick> all;
        std::fill(dirty_q.begin(), dirty_q.end(), 1);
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
            int most = std::max(1, std::min((goal - count + 3) / 4, (int)(count * 0.15)));
            if (!commit(c, goal - count, most)) break;
        }
    }
    void shrink(int goal) {
        vector<Pick> star_c, edge_c;
        std::fill(dirty_p.begin(), dirty_p.end(), 1);
        while (count > goal) {
            star_c.resize(p.size());
            vector<uint32_t> todo;
            for (uint32_t v = 0; v < p.size(); v++) if (dirty_p[v]) { dirty_p[v] = 0; todo.push_back(v); }
            parallel_for((int)todo.size(), [&](int b, int e) { for (int i = b; i < e; i++) star_c[todo[i]] = shrink_at(todo[i]); });
            vector<Pick> c;
            for (auto& a : star_c) if (a.key > -INFINITY && !star[a.v].empty()) c.push_back(a);
            int most = std::max(1, (count - goal + 3) / 6);
            if (!commit(c, 0, most)) break;
        }
    }
    void move(int goal, int sweeps, int far) {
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
    void log(const char* s) { if (getenv("LOG")) fprintf(stderr, "%s n %d sse %.0f E %.0f price %.0f\n", s, count, total(), total() + price * count, price); }
    void run(int goal, int rounds) {
        price = total() / std::max(goal, 1) / 4;
        grow(goal);
        log("grow");
        price = total() / count * KN("PK", 0.6);
        double F = KN("F", 0.5);
        int free = (int)(goal * KN("FREE", 1));
        for (int r = 0; r < rounds; r++) {
            move(free, (int)KN("SW", 2), 1);
            log("move");
            shrink((int)(goal * (1 - F * (rounds - r) / rounds)));
            log("shrink");
            grow(goal);
            log("grow");
            price = total() / count * KN("PK", 0.6);
        }
        for (int k = 0; k < 3; k++) { move(goal, 3, k == 0); grow(goal); log("end"); }
    }
};
}

vector<Polygon> fit_mesh(const Image& src, int target, int rounds, vector<Pt>& points) {
    Fit f(src);
    f.run(target, rounds);
    points.clear();
    if (getenv("LOG")) for (auto& a : f.q) if (a.n) { Sum x = f.sums(a); PolySums y = f.rs.of(a); if ((uint64_t)x.s[0] != y.s[0] || (uint64_t)x.s[3] != y.s2 || (uint64_t)x.s[4] != y.n) puts("MISMATCH"); }
    vector<uint32_t> id(f.p.size(), 0);
    for (size_t v = 0; v < f.p.size(); v++) if (!f.star[v].empty()) { id[v] = (uint32_t)points.size(); points.push_back(f.p[v]); }
    vector<Polygon> out;
    for (auto& a : f.q) {
        if (!a.n) continue;
        Sum s = f.sums(a);
        for (int k = 0; k < a.n; k++) a.s[k] = id[a.s[k]];
        auto mean = [&](int c) { return (uint8_t)((2 * s.s[c] + s.s[4]) / (2 * s.s[4])); };
        a.color = s.s[4] ? Rgb{mean(0), mean(1), mean(2)} : src.at(a.v[0].x, a.v[0].y);
        out.push_back(a);
    }
    return out;
}
