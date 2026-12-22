#include "fit.h"

using std::vector;

namespace {
void run(fit::Mesh<fit::Plain>& f, int goal, int rounds) {
    f.price = f.total() / std::max(goal, 1) / 4;
    f.grow(goal);
    f.wide = fit::WIDE;
    f.price = f.total() / f.count * 0.6;
    for (int r = 0; r < rounds; r++) {
        f.move(goal, 2, true);
        f.shrink((int)(goal * (1 - 0.5 * (rounds - r) / rounds)));
        f.grow(goal);
        f.price = f.total() / f.count * 0.6;
    }
    for (int k = 0; k < 3; k++) { f.move(goal, 3, k == 0); f.grow(goal); }
}
}

vector<Polygon> fit_mesh(const Image& src, int target, int rounds, vector<Pt>& points) {
    if (src.w < 2 || src.h < 2 || src.w > MAX_DIM || src.h > MAX_DIM) return {};
    fit::Plain on(src);
    fit::Mesh<fit::Plain> f(on);
    f.thorough = true;
    run(f, std::max(target, 1), rounds);
    points.clear();
    vector<uint32_t> id(f.p.size(), 0);
    for (size_t v = 0; v < f.p.size(); v++) if (!f.star[v].empty()) { id[v] = (uint32_t)points.size(); points.push_back(f.p[v]); }
    vector<Polygon> out;
    for (auto& a : f.q) {
        if (!a.n) continue;
        auto s = f.sums(a);
        for (int k = 0; k < a.n; k++) a.s[k] = id[a.s[k]];
        auto mean = [&](int c) { return (uint8_t)((2 * s.s[c] + s.s[4]) / (2 * s.s[4])); };
        a.color = s.s[4] ? Rgb{mean(0), mean(1), mean(2)} : src.at(a.v[0].x, a.v[0].y);
        out.push_back(a);
    }
    return out;
}
