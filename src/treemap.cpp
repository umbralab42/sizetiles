#include "treemap.h"
#include <algorithm>

namespace {
struct Ctx {
    const Tree& t;
    const MapStyle& s;
    std::vector<Item>& out;
};

void place(Ctx& c, u32 node, Box r, u8 depth);

void children(Ctx& c, u32 dir, Box a, u8 depth) {
    const Node& d = c.t.nodes[dir];
    if (!d.size || a.w <= 0 || a.h <= 0) return;
    const double scale = (double)a.w * a.h / (double)d.size;
    u32 i = d.first, end = d.first + d.count;
    while (i < end && a.w >= 1 && a.h >= 1) {
        const double side = (std::min)(a.w, a.h);
        // Grow the row while its worst aspect ratio keeps improving.
        double sum = 0, best = 1e300, lo = 0, hi = 0;
        u32 j = i;
        for (; j < end; j++) {
            double v = c.t.nodes[j].size * scale;
            if (v <= 0 || (c.t.nodes[j].flags & F_GONE)) continue;
            double s2 = sum + v, l2 = sum ? (std::min)(lo, v) : v, h2 = (std::max)(hi, v);
            double worst = (std::max)(side * side * h2 / (s2 * s2), s2 * s2 / (side * side * l2));
            if (worst > best) break;
            best = worst, sum = s2, lo = l2, hi = h2;
        }
        if (sum <= 0 || hi < 1) return;     // the rest is smaller than a pixel
        const bool vertical = a.w >= a.h;
        const float thick = (float)(std::min)(sum / side, (double)(vertical ? a.w : a.h));
        double pos = 0;
        for (; i < j; i++) {
            const Node& n = c.t.nodes[i];
            if (!n.size || (n.flags & F_GONE)) continue;
            float len = (float)(n.size * scale / sum * side);
            Box r = vertical ? Box{a.x, a.y + (float)pos, thick, len} : Box{a.x + (float)pos, a.y, len, thick};
            pos += len;
            place(c, i, r, depth);
        }
        if (vertical) a.x += thick, a.w -= thick;
        else a.y += thick, a.h -= thick;
    }
}

void place(Ctx& c, u32 node, Box r, u8 depth) {
    const Node& n = c.t.nodes[node];
    const MapStyle& s = c.s;
    bool open = (n.flags & F_DIR) && n.count && r.w >= s.minSide && r.h >= s.minSide && depth < 60;
    bool header = open && r.w >= s.header * 2.6f && r.h >= s.header * 2.2f;
    c.out.push_back({r, node, depth, !open, header});
    if (!open) return;
    float pad = header ? s.pad : s.pad / 2, top = header ? s.header : pad;
    children(c, node, {r.x + pad, r.y + top, r.w - 2 * pad, r.h - top - pad}, depth + 1);
}
}

void layoutMap(const Tree& t, u32 view, Box area, const MapStyle& s, std::vector<Item>& out) {
    out.clear();
    Ctx c{t, s, out};
    children(c, view, area, 1);
}
