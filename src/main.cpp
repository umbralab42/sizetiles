#include "core.h"
#include "lang.h"
#include "shellops.h"
#include "treemap.h"
#include <windowsx.h>
#include <commctrl.h>
#include <d2d1.h>
#include <delayimp.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <cmath>

using D2D1::ColorF;

namespace {
template <class T> void drop(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

enum Screen { HOME, SCANNING, VIEW };
enum Act { A_HOME = 1, A_RESCAN, A_FAST, A_CANCEL, A_FOLDER, A_DRIVE, A_CRUMB, A_KIND, A_UP };
enum Cmd { C_OPEN = 1, C_REVEAL, C_COPY, C_ZOOM, C_RECYCLE };
constexpr UINT WM_SCANNED = WM_APP + 1;
constexpr UINT_PTR T_SCAN = 1, T_SEARCH = 2;

struct Btn { Box r; Act act; u32 arg; };
struct Row { u32 node; u16 depth; };
struct Drive { wchar_t letter; UINT type; u64 total, freeB; std::wstring label, fs; };
struct ScanJob { std::wstring root; Progress p; Tree tree; bool ok = false; };

struct Theme { ColorF bg, panel, text, dim, line, hover, sel, accent, warn; };
const Theme DARK{ColorF(0x14161B), ColorF(0x1B1E24), ColorF(0xE8EAEE), ColorF(0x9AA1AD), ColorF(0x2B2F38), ColorF(0x262A33), ColorF(0x2D3B57), ColorF(0x6FA8FF), ColorF(0xE8A33D)};
const Theme LIGHT{ColorF(0xF4F5F7), ColorF(0xFFFFFF), ColorF(0x1A1D23), ColorF(0x5C6470), ColorF(0xDDE0E6), ColorF(0xEBEDF1), ColorF(0xD6E4FB), ColorF(0x2368D1), ColorF(0x9A5B00)};

const u32 KIND_COLOR[K_COUNT] = {0x7D8798, 0x8B7CF6, 0xEC6A9C, 0x35B6C9, 0xE8A33D, 0x5B9DF0, 0x4CC38A, 0xE8735A, 0xA9B84C};
constexpr wchar_t APP[] = L"SizeTiles";

const wchar_t* const* g_text = LANGS[0].text;
const wchar_t* tr(int id) { return g_text[id]; }
// Replaces {0} and {1}; word order differs between languages.
std::wstring tr(int id, const std::wstring& a, const std::wstring& b = L"") {
    std::wstring s = tr(id);
    // {1} goes first, because the text put instead of {0} may itself contain braces.
    size_t p1 = s.find(L"{1}"), p0 = s.find(L"{0}");
    if (p1 != std::wstring::npos && p1 > p0) s.replace(p1, 3, b);
    if (p0 != std::wstring::npos) s.replace(p0, 3, a);
    if (p1 != std::wstring::npos && p1 < p0) s.replace(p1, 3, b);
    return s;
}
const wchar_t* kindName(int k) { return tr(S_OTHER + k); }

HWND g_wnd, g_edit;
WNDPROC g_editProc;
HBRUSH g_editBrush;
HFONT g_editFont;
Theme g_th = DARK;
bool g_dark = true, g_elevated;
float g_s = 1;      // pixels per DIP; everything below is laid out in pixels
int g_w, g_h;

ID2D1Factory* g_d2d;
IDWriteFactory* g_dw;
ID2D1HwndRenderTarget* g_rt;
ID2D1SolidColorBrush* g_br;
IDWriteTextFormat *g_fText, *g_fBold, *g_fSmall, *g_fTitle, *g_fBig, *g_fIcon;

Screen g_screen = HOME;
std::vector<Drive> g_drives;
std::vector<Btn> g_btns;
int g_hotBtn = -1;
ScanJob* g_job;
Tree g_tree;
std::wstring g_error;
bool g_busy;        // a modal shell operation is running

float g_split = 0.34f;
bool g_dragSplit, g_dragBar;
std::vector<Row> g_rows;
float g_scroll, g_barGrab;
int g_hotRow = -1;
bool g_searching;
u32 g_foundCount;
u64 g_foundSize;
int g_kind = -1;    // legend filter
u64 g_kindSize[K_COUNT];

u32 g_view, g_sel = NONE;
std::vector<Item> g_items;
ID2D1Bitmap* g_mapBmp;
bool g_mapDirty = true;
int g_hot = -1;     // hovered map item
float g_mx = -1, g_my = -1;
int g_wheel;

struct Anim {
    ID2D1Bitmap* old = nullptr;
    Box r;
    bool in;
    double t0;
} g_anim;

float S(float v) { return v * g_s; }
double now() {
    LARGE_INTEGER f, a;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    return (double)a.QuadPart / f.QuadPart;
}
void redraw() { InvalidateRect(g_wnd, nullptr, FALSE); }

// ---- layout of the window ----

float topH() { return S(52); }
float botH() { return S(34); }
Box listBox() {
    float w = std::clamp(g_w * g_split, S(220), (std::max)(S(220), g_w - S(300)));
    return {0, topH(), std::round(w), g_h - topH() - botH()};
}
Box mapBox() {
    Box l = listBox();
    float x = l.w + S(5);
    return {x, l.y, (std::max)(0.f, g_w - x - S(8)), l.h};
}
float rowH() { return std::round(S(27)); }
float listHead() { return S(30); }
float listView() { return listBox().h - listHead(); }
float maxScroll() { return (std::max)(0.f, g_rows.size() * rowH() - listView()); }
Box barThumb() {
    Box l = listBox();
    float total = g_rows.size() * rowH(), vis = listView();
    if (total <= vis) return {0, 0, 0, 0};
    float h = (std::max)(S(28), vis * vis / total);
    return {l.w - S(9), l.y + listHead() + (vis - h) * (g_scroll / maxScroll()), S(7), h};
}
Box searchBox() { return {g_w - S(248), S(10), S(238), S(32)}; }

// ---- drawing helpers ----

ColorF mix(ColorF a, ColorF b, float t) { return ColorF(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t); }
D2D1_RECT_F R(Box b) { return D2D1::RectF(b.x, b.y, b.x + b.w, b.y + b.h); }

void fill(ID2D1RenderTarget* t, Box b, ColorF c, float radius = 0) {
    g_br->SetColor(c);
    if (radius > 0) t->FillRoundedRectangle(D2D1::RoundedRect(R(b), radius, radius), g_br);
    else t->FillRectangle(R(b), g_br);
}
void stroke(ID2D1RenderTarget* t, Box b, ColorF c, float w, float radius) {
    g_br->SetColor(c);
    b = {b.x + w / 2, b.y + w / 2, b.w - w, b.h - w};
    t->DrawRoundedRectangle(D2D1::RoundedRect(R(b), radius, radius), g_br, w);
}
enum Align { LEFT, RIGHT, CENTER };
void text(ID2D1RenderTarget* t, const wchar_t* s, size_t n, IDWriteTextFormat* f, Box b, ColorF c, Align a = LEFT) {
    if (b.w <= 0 || b.h <= 0) return;
    f->SetTextAlignment(a == LEFT ? DWRITE_TEXT_ALIGNMENT_LEADING : a == RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER);
    g_br->SetColor(c);
    t->DrawText(s, (UINT32)n, f, R(b), g_br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
void text(const std::wstring& s, IDWriteTextFormat* f, Box b, ColorF c, Align a = LEFT) { text(g_rt, s.c_str(), s.size(), f, b, c, a); }
float measure(const std::wstring& s, IDWriteTextFormat* f) {
    IDWriteTextLayout* l = nullptr;
    DWRITE_TEXT_METRICS m{};
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    if (SUCCEEDED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 1e5f, 100, &l))) {
        l->GetMetrics(&m);
        l->Release();
    }
    return std::ceil(m.widthIncludingTrailingWhitespace);
}

IDWriteTextFormat* makeFormat(const wchar_t* face, float size, DWRITE_FONT_WEIGHT w) {
    IDWriteTextFormat* f = nullptr;
    g_dw->CreateTextFormat(face, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, S(size), tr(S_LOCALE), &f);
    if (!f) return nullptr;
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    IDWriteInlineObject* dots = nullptr;
    if (SUCCEEDED(g_dw->CreateEllipsisTrimmingSign(f, &dots))) {
        DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        f->SetTrimming(&tr, dots);
        dots->Release();
    }
    return f;
}

void makeFonts() {
    drop(g_fText), drop(g_fBold), drop(g_fSmall), drop(g_fTitle), drop(g_fBig), drop(g_fIcon);
    const wchar_t* ui = L"Segoe UI";
    g_fText = makeFormat(ui, 13, DWRITE_FONT_WEIGHT_NORMAL);
    g_fBold = makeFormat(ui, 13, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    g_fSmall = makeFormat(ui, 12, DWRITE_FONT_WEIGHT_NORMAL);
    g_fTitle = makeFormat(ui, 17, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    g_fBig = makeFormat(ui, 32, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    g_fIcon = makeFormat(L"Segoe MDL2 Assets", 14, DWRITE_FONT_WEIGHT_NORMAL);
    if (g_editFont) DeleteObject(g_editFont);
    g_editFont = CreateFontW(-(int)S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, ui);
    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_editFont, TRUE);
}

void discardTarget() {
    drop(g_anim.old), drop(g_mapBmp), drop(g_br), drop(g_rt);
    g_mapDirty = true;
}

bool ensureTarget() {
    if (g_rt) return true;
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96, 96);
    if (FAILED(g_d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(g_wnd, D2D1::SizeU(g_w, g_h)), &g_rt))) return false;
    if (FAILED(g_rt->CreateSolidColorBrush(ColorF(0), &g_br))) {
        discardTarget();
        return false;
    }
    g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    return true;
}

// ---- treemap picture ----

ColorF leafColor(u32 i) {
    const Node& n = g_tree.nodes[i];
    if ((g_searching && !(n.flags & F_HIT)) || (g_kind >= 0 && n.kind != g_kind)) return mix(g_th.bg, ColorF(KIND_COLOR[n.kind]), .13f);
    ColorF c(KIND_COLOR[n.kind]);
    // Slight per-item variation separates neighbours of the same kind.
    float v = ((i * 2654435761u) >> 24) / 255.f * .22f - .11f;
    return v > 0 ? mix(c, ColorF(0xFFFFFF), v) : mix(c, ColorF(0), -v);
}
ColorF dirColor(int depth) { return mix(g_th.panel, g_th.text, .035f + .03f * (float)(std::min)(depth, 7)); }

void renderMap() {
    g_mapDirty = false;
    drop(g_mapBmp);
    g_hot = -1;
    Box m = mapBox();
    m.w = std::floor(m.w), m.h = std::floor(m.h);
    if (m.w < 8 || m.h < 8) {
        g_items.clear();
        return;
    }
    layoutMap(g_tree, g_view, {0, 0, m.w, m.h}, {S(2), S(19), S(14)}, g_items);
    ID2D1BitmapRenderTarget* t = nullptr;
    if (FAILED(g_rt->CreateCompatibleRenderTarget(D2D1::SizeF(m.w, m.h), &t))) return;
    t->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    t->BeginDraw();
    t->Clear(g_th.bg);
    const ColorF ink(0x10131A);
    for (const Item& i : g_items) {
        const Node& n = g_tree.nodes[i.node];
        float x0 = std::round(i.r.x), y0 = std::round(i.r.y);
        Box b{x0, y0, std::round(i.r.x + i.r.w) - x0, std::round(i.r.y + i.r.h) - y0};
        if (b.w < 1 || b.h < 1) continue;
        // One pixel gap, unless the block is nothing but the gap.
        if (b.w > 2) b.w -= 1;
        if (b.h > 2) b.h -= 1;
        float rad = (std::min)(b.w, b.h) > S(16) ? S(3) : 0;
        const wchar_t* name = g_tree.names.data() + n.name;
        if (!i.leaf) {
            fill(t, b, dirColor(i.depth), rad);
            if (i.header) {
                Box h{b.x + S(6), b.y, b.w - S(12), S(19)};
                std::wstring sz = fmtSize(n.size);
                float sw = S(62);
                if (h.w > S(130)) {
                    text(t, sz.c_str(), sz.size(), g_fSmall, {h.x + h.w - sw, h.y, sw, h.h}, g_th.dim, RIGHT);
                    h.w -= sw + S(4);
                }
                text(t, name, n.len, g_fSmall, h, g_th.text);
            }
            continue;
        }
        fill(t, b, leafColor(i.node), rad);
        if (b.w < S(44) || b.h < S(18)) continue;
        bool faded = (g_searching && !(n.flags & F_HIT)) || (g_kind >= 0 && n.kind != g_kind);
        ColorF c = faded ? g_th.dim : ink;
        Box l{b.x + S(6), b.y + S(1), b.w - S(10), S(18)};
        text(t, name, n.len, g_fSmall, l, c);
        if (b.h > S(38)) {
            std::wstring sz = fmtSize(n.size);
            l.y += S(16);
            text(t, sz.c_str(), sz.size(), g_fSmall, l, faded ? c : mix(ink, leafColor(i.node), .22f));
        }
    }
    if (SUCCEEDED(t->EndDraw())) t->GetBitmap(&g_mapBmp);
    t->Release();
}

int itemOf(u32 node) {
    for (size_t k = 0; k < g_items.size(); k++) if (g_items[k].node == node) return (int)k;
    return -1;
}

void setView(u32 v) {
    if (v == g_view || !(g_tree.nodes[v].flags & F_DIR) || !g_tree.nodes[v].count) return;
    u32 from = g_view;
    BOOL motion = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &motion, 0);
    drop(g_anim.old);
    bool in = g_tree.inside(v, from), out = g_tree.inside(from, v);
    Box m = mapBox(), r{m.w * .3f, m.h * .3f, m.w * .4f, m.h * .4f};
    if (in) {
        int k = itemOf(v);
        if (k >= 0) r = g_items[k].r;
    }
    if (motion && (in || out) && g_mapBmp) {
        g_anim.old = g_mapBmp;
        g_mapBmp = nullptr;
    }
    g_view = v;
    if (ensureTarget()) renderMap();
    if (out) {
        int k = itemOf(from);
        if (k >= 0) r = g_items[k].r;
    }
    g_anim.r = {r.x, r.y, (std::max)(r.w, 2.f), (std::max)(r.h, 2.f)};
    g_anim.in = in;
    g_anim.t0 = now();
    redraw();
}

void drawMap() {
    Box m = mapBox();
    m.w = std::floor(m.w), m.h = std::floor(m.h);
    if (!g_mapBmp) return;
    g_rt->PushAxisAlignedClip(R(m), D2D1_ANTIALIAS_MODE_ALIASED);
    float e = 1;
    if (g_anim.old) {
        float k = (float)((now() - g_anim.t0) / .22);
        if (k >= 1) drop(g_anim.old);
        else e = 1 - (1 - k) * (1 - k) * (1 - k);
    }
    if (g_anim.old) {
        // `inner` grows from its block to the whole map (or shrinks back into it),
        // while `outer` is scaled around it by the same transform.
        ID2D1Bitmap* inner = g_anim.in ? g_mapBmp : g_anim.old;
        ID2D1Bitmap* outer = g_anim.in ? g_anim.old : g_mapBmp;
        float p = g_anim.in ? e : 1 - e;
        Box a = g_anim.r, c{a.x * (1 - p), a.y * (1 - p), a.w + (m.w - a.w) * p, a.h + (m.h - a.h) * p};
        float sx = c.w / a.w, sy = c.h / a.h;
        g_rt->DrawBitmap(outer, R({m.x + c.x - a.x * sx, m.y + c.y - a.y * sy, m.w * sx, m.h * sy}));
        g_rt->DrawBitmap(inner, R({m.x + c.x, m.y + c.y, c.w, c.h}), p);
        redraw();
    } else {
        g_rt->DrawBitmap(g_mapBmp, R(m));
        auto outline = [&](int k, ColorF c, float w) {
            if (k < 0) return;
            Box b = g_items[k].r;
            stroke(g_rt, {m.x + std::round(b.x), m.y + std::round(b.y), std::round(b.w), std::round(b.h)}, c, w, S(3));
        };
        if (g_sel != NONE && g_sel != g_view) outline(itemOf(g_sel), g_th.accent, S(3));
        outline(g_hot, g_dark ? ColorF(0xFFFFFF) : ColorF(0x10131A), S(2));
    }
    if (g_tree.nodes[g_view].size == 0) text(tr(S_NOTHING_HERE), g_fText, m, g_th.dim, CENTER);
    g_rt->PopAxisAlignedClip();
}

// ---- list ----

void addRows(u32 dir, u16 depth) {
    const Node& d = g_tree.nodes[dir];
    for (u32 i = d.first; i < d.first + d.count; i++) {
        if (g_tree.nodes[i].flags & F_GONE) continue;
        g_rows.push_back({i, depth});
        if (g_tree.nodes[i].flags & F_OPEN) addRows(i, depth + 1);
    }
}
void clampScroll() { g_scroll = std::clamp(g_scroll, 0.f, maxScroll()); }

void rebuildRows() {
    g_rows.clear();
    g_hotRow = -1;
    if (g_searching) {
        for (u32 i = 1; i < g_tree.nodes.size(); i++) {
            const Node& n = g_tree.nodes[i];
            // Items inside a matching folder are already covered by that folder's row.
            if ((n.flags & F_HIT) && !(n.flags & F_GONE) && (n.parent == 0 || !(g_tree.nodes[n.parent].flags & F_HIT))) g_rows.push_back({i, 0});
        }
        g_foundCount = (u32)g_rows.size();
        g_foundSize = 0;
        for (Row& r : g_rows) g_foundSize += g_tree.nodes[r.node].size;
        auto bigger = [](const Row& a, const Row& b) { return g_tree.nodes[a.node].size != g_tree.nodes[b.node].size ? g_tree.nodes[a.node].size > g_tree.nodes[b.node].size : a.node < b.node; };
        size_t keep = (std::min)(g_rows.size(), (size_t)5000);
        std::partial_sort(g_rows.begin(), g_rows.begin() + keep, g_rows.end(), bigger);
        g_rows.resize(keep);
    } else {
        g_rows.push_back({0, 0});
        if (g_tree.nodes[0].flags & F_OPEN) addRows(0, 1);
    }
    clampScroll();
}

void scrollToSel() {
    for (size_t k = 0; k < g_rows.size(); k++)
        if (g_rows[k].node == g_sel) {
            float y = k * rowH();
            if (y < g_scroll || y + rowH() > g_scroll + listView()) g_scroll = y - listView() / 3;
            break;
        }
    clampScroll();
}

// Selecting on the map opens the way to the item in the list.
void selectFromMap(u32 i) {
    g_sel = i;
    if (!g_searching) {
        for (u32 p = i; p != 0;) {
            p = g_tree.nodes[p].parent;
            g_tree.nodes[p].flags |= F_OPEN;
        }
        rebuildRows();
    }
    scrollToSel();
    redraw();
}

void selectFromList(u32 i) {
    g_sel = i;
    if (i != g_view && !g_tree.inside(i, g_view)) {
        // Zoom out just enough to make the item visible.
        u32 v = g_view;
        while (!g_tree.inside(i, v)) v = g_tree.nodes[v].parent;
        setView(v);
    }
    redraw();
}

void toggle(u32 i) {
    Node& n = g_tree.nodes[i];
    if (g_searching || !(n.flags & F_DIR) || !n.count) return;
    n.flags ^= F_OPEN;
    rebuildRows();
    redraw();
}

void runSearch() {
    wchar_t q[256];
    int n = GetWindowTextW(g_edit, q, 256);
    static wchar_t* fold;
    if (!fold) {
        fold = (wchar_t*)HeapAlloc(GetProcessHeap(), 0, 65536 * sizeof(wchar_t));
        if (!fold) return;
        for (u32 c = 0; c < 65536; c++) fold[c] = (wchar_t)c;
        CharLowerBuffW(fold + 1, 65535);
    }
    for (int i = 0; i < n; i++) q[i] = fold[q[i]];
    bool was = g_searching;
    g_searching = n > 0;
    if (!was && g_searching) g_view = 0;    // matches may be anywhere
    if (!was && !g_searching) return;
    for (u32 i = 1; g_searching && i < g_tree.nodes.size(); i++) {
        Node& x = g_tree.nodes[i];
        bool hit = x.parent != 0 && (g_tree.nodes[x.parent].flags & F_HIT);
        const wchar_t* s = g_tree.names.data() + x.name;
        for (int o = 0; !hit && o + n <= x.len; o++) {
            int k = 0;
            while (k < n && fold[s[o + k]] == q[k]) k++;
            hit = k == n;
        }
        x.flags = (u8)(hit ? x.flags | F_HIT : x.flags & ~F_HIT);
    }
    g_scroll = 0;
    rebuildRows();
    if (!g_searching && g_sel != NONE) selectFromMap(g_sel);
    g_mapDirty = true;
    redraw();
}

void drawList() {
    Box l = listBox();
    fill(g_rt, l, g_th.panel);
    std::wstring head = tr(S_LIST_HEAD);
    if (g_searching) head = g_foundCount ? std::wstring(tr(S_FOUND)) + L": " + fmtCount(g_foundCount) + L"  ·  " + fmtSize(g_foundSize) : tr(S_NOT_FOUND);
    text(head, g_fSmall, {S(14), l.y, l.w - S(28), listHead()}, g_th.dim);

    Box body{l.x, l.y + listHead(), l.w, listView()};
    g_rt->PushAxisAlignedClip(R(body), D2D1_ANTIALIAS_MODE_ALIASED);
    const float h = rowH();
    for (size_t k = (size_t)(g_scroll / h); k < g_rows.size(); k++) {
        float y = std::round(body.y + k * h - g_scroll);
        if (y > body.y + body.h) break;
        const Row& r = g_rows[k];
        const Node& n = g_tree.nodes[r.node];
        Box row{S(6), y, l.w - S(18), h - 1};
        if (r.node == g_sel) fill(g_rt, row, g_th.sel, S(4));
        else if ((int)k == g_hotRow) fill(g_rt, row, g_th.hover, S(4));

        u64 whole = g_searching ? g_tree.nodes[0].size : g_tree.nodes[n.parent].size;
        double pct = whole ? 100.0 * n.size / whole : 0;
        float x = S(10) + (std::min)(r.depth * S(13), l.w * .4f);
        const float right = l.w - S(16), sizeW = S(62), barW = S(46);
        const bool dir = n.flags & F_DIR;
        if (dir && n.count && !g_searching) text(n.flags & F_OPEN ? L"\uE70D" : L"\uE76C", g_fIcon, {x, y, S(14), h}, g_th.dim, CENTER);
        x += S(18);
        if (dir) text(n.flags & F_LINK ? L"\uE71B" : L"\uE8D5", g_fIcon, {x, y, S(16), h}, n.flags & F_DENIED ? g_th.warn : ColorF(KIND_COLOR[n.kind]), CENTER);
        else fill(g_rt, {x + S(3), y + h / 2 - S(5), S(10), S(10)}, ColorF(KIND_COLOR[n.kind]), S(2.5f));
        x += S(22);

        Box bar{right - sizeW - barW - S(4), y + h / 2 - S(2.5f), barW, S(5)};
        fill(g_rt, bar, g_th.line, S(2.5f));
        if (pct > 0) fill(g_rt, {bar.x, bar.y, (std::max)(S(2), bar.w * (float)(std::min)(pct, 100.0) / 100), bar.h}, ColorF(KIND_COLOR[n.kind]), S(2.5f));
        text(n.flags & F_HARD ? std::wstring(tr(S_LINKED)) : fmtSize(n.size), g_fSmall, {right - sizeW, y, sizeW, h}, g_th.dim, RIGHT);

        std::wstring name = g_tree.name(r.node);
        if (n.flags & F_DENIED) name += std::wstring(L"  (") + tr(S_NO_ACCESS) + L")";
        float nameW = bar.x - S(8) - x;
        if (g_searching && n.parent) {
            float used = (std::min)(measure(name, g_fText) + S(8), nameW);
            text(g_tree.path(n.parent), g_fSmall, {x + used, y, nameW - used, h}, g_th.dim);
        }
        text(name, dir ? g_fBold : g_fText, {x, y, nameW, h}, g_th.text);
    }
    g_rt->PopAxisAlignedClip();
    Box th = barThumb();
    if (th.w > 0) fill(g_rt, th, mix(g_th.panel, g_th.text, g_dragBar || th.has(g_mx, g_my) ? .45f : .22f), th.w / 2);
}

// ---- buttons, bars, tooltip ----

bool hotBtn() { return g_hotBtn == (int)g_btns.size(); }
float buttonWidth(const std::wstring& label) { return measure(label, g_fText) + S(46); }
void button(Box b, const wchar_t* icon, const std::wstring& label, Act a, u32 arg = 0, bool primary = false) {
    ColorF bg = primary ? g_th.accent : g_th.panel;
    if (hotBtn()) bg = mix(bg, g_th.text, .12f);
    ColorF fg = primary ? (g_dark ? ColorF(0x10131A) : ColorF(0xFFFFFF)) : g_th.text;
    fill(g_rt, b, bg, S(6));
    if (!primary) stroke(g_rt, b, g_th.line, S(1), S(6));
    if (label.empty()) text(icon, g_fIcon, b, fg, CENTER);
    else {
        text(icon, g_fIcon, {b.x + S(8), b.y, S(18), b.h}, fg, CENTER);
        text(label, g_fText, {b.x + S(31), b.y, b.w - S(36), b.h}, fg);
    }
    g_btns.push_back({b, a, arg});
}

// Direct MFT access needs a whole local drive and administrator rights.
bool canGoFaster() { return !g_elevated && !g_tree.mft && g_tree.root.size() == 3 && (g_tree.seconds > 2 || g_tree.denied); }

void drawTop() {
    float x = S(10), y = S(10), h = S(32);
    button({x, y, h, h}, L"\uE80F", L"", A_HOME);
    button({x += h + S(6), y, h, h}, L"\uE72C", L"", A_RESCAN);
    button({x += h + S(6), y, h, h}, L"\uE74A", L"", A_UP);
    x += h + S(12);
    float end = searchBox().x - S(10);
    if (canGoFaster()) {
        float w = buttonWidth(tr(S_FULL_ACCESS));
        button({end - w, y, w, h}, L"\uEA18", tr(S_FULL_ACCESS), A_FAST);
        end -= w + S(10);
    }
    std::vector<u32> chain;
    for (u32 i = g_view;; i = g_tree.nodes[i].parent) {
        chain.push_back(i);
        if (!i) break;
    }
    // Keep as many trailing crumbs as fit; the current folder always stays.
    std::vector<float> ws;
    float used = 0;
    size_t keep = 0;
    for (; keep < chain.size(); keep++) {
        float w = (std::min)(measure(g_tree.name(chain[keep]), g_fBold) + S(14), S(230));
        if (keep && used + w + S(34) > end - x) break;
        ws.push_back(w);
        used += w + S(14);
    }
    if (keep < chain.size()) {
        text(L"…", g_fText, {x, y, S(18), h}, g_th.dim, CENTER);
        x += S(18);
    }
    for (size_t k = keep; k--;) {
        Box b{x, y, (std::min)(ws[k], end - x), h};
        if (b.w <= 0) break;
        if (k && hotBtn()) fill(g_rt, b, g_th.hover, S(6));
        text(g_tree.name(chain[k]), k ? g_fText : g_fBold, {b.x + S(6), b.y, b.w - S(8), h}, k ? g_th.dim : g_th.text);
        if (k) {
            g_btns.push_back({b, A_CRUMB, chain[k]});
            text(L"\uE76C", g_fIcon, {b.x + b.w, y, S(14), h}, g_th.dim, CENTER);
        }
        x += b.w + S(14);
    }
    Box s = searchBox();
    fill(g_rt, s, g_th.panel, S(6));
    stroke(g_rt, s, GetFocus() == g_edit ? g_th.accent : g_th.line, S(1), S(6));
    text(L"\uE721", g_fIcon, {s.x + S(7), s.y, S(18), s.h}, g_th.dim, CENTER);
}

void drawBottom() {
    float y = g_h - botH(), h = botH();
    std::wstring info = std::wstring(tr(S_FILES)) + L": " + fmtCount(g_tree.nodes[0].files) + L"  ·  " + fmtNumber(g_tree.seconds, g_tree.seconds < 10) + L" " + tr(S_SEC);
    if (g_tree.denied) info = std::wstring(tr(S_DENIED)) + L": " + fmtCount(g_tree.denied) + L"  ·  " + info;
    float iw = measure(info, g_fSmall);
    text(info, g_fSmall, {g_w - iw - S(14), y, iw + S(4), h}, g_th.dim, RIGHT);

    u8 order[K_COUNT];
    for (u8 k = 0; k < K_COUNT; k++) order[k] = k;
    std::sort(order, order + K_COUNT, [](u8 a, u8 b) { return g_kindSize[a] > g_kindSize[b]; });
    float x = S(8), end = g_w - iw - S(28);
    for (u8 k : order) {
        if (!g_kindSize[k]) break;
        std::wstring sz = fmtSize(g_kindSize[k]);
        float nw = measure(kindName(k), g_fSmall), w = nw + measure(sz, g_fSmall) + S(38);
        if (x + w > end) break;
        Box b{x, y + S(5), w, h - S(10)};
        if (g_kind == k) fill(g_rt, b, g_th.sel, S(5));
        else if (hotBtn()) fill(g_rt, b, g_th.hover, S(5));
        fill(g_rt, {x + S(8), y + h / 2 - S(5), S(10), S(10)}, ColorF(KIND_COLOR[k]), S(2.5f));
        text(kindName(k), g_fSmall, {x + S(23), y, nw + S(2), h}, g_th.text);
        text(sz, g_fSmall, {x + S(28) + nw, y, w, h}, g_th.dim);
        g_btns.push_back({b, A_KIND, k});
        x += w + S(3);
    }
}

void drawTip() {
    if (g_hot < 0 || g_anim.old || g_dragSplit || g_dragBar) return;
    u32 i = g_items[g_hot].node;
    const Node& n = g_tree.nodes[i];
    std::wstring name = g_tree.name(i), line = fmtSize(n.size);
    u64 whole = g_tree.nodes[g_view].size;
    line += L"  ·  " + fmtNumber(whole ? 100.0 * n.size / whole : 0, 1) + L"%";
    line += L"  ·  ";
    line += n.flags & F_DIR ? std::wstring(tr(S_FILES)) + L": " + fmtCount(n.files) : std::wstring(kindName(n.kind));
    std::wstring where = g_tree.path(n.parent);
    float w = (std::max)({measure(name, g_fBold), measure(line, g_fText), measure(where, g_fSmall)});
    w = std::ceil((std::min)(w, S(420))) + S(24);
    float h = S(70), x = g_mx + S(16), y = g_my + S(18);
    if (x + w > g_w - S(6)) x = (std::max)(S(6), g_mx - w - S(10));
    if (y + h > g_h - S(6)) y = g_my - h - S(10);
    Box b{std::round(x), std::round(y), w, h};
    fill(g_rt, b, g_dark ? ColorF(0x0C0E12) : ColorF(0xFFFFFF), S(7));
    stroke(g_rt, b, mix(g_th.line, g_th.text, .2f), S(1), S(7));
    text(name, g_fBold, {b.x + S(12), b.y + S(6), w - S(20), S(20)}, g_th.text);
    text(line, g_fText, {b.x + S(12), b.y + S(25), w - S(20), S(20)}, g_th.text);
    text(where, g_fSmall, {b.x + S(12), b.y + S(44), w - S(20), S(19)}, g_th.dim);
}

// ---- home and progress screens ----

void loadDrives() {
    g_drives.clear();
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(mask >> i & 1)) continue;
        Drive d{(wchar_t)(L'A' + i)};
        wchar_t root[] = {d.letter, L':', L'\\', 0}, label[64] = L"", fs[32] = L"";
        d.type = GetDriveTypeW(root);
        if (d.type == DRIVE_REMOTE) continue;   // the app never touches the network
        ULARGE_INTEGER a, t, f;
        if (!GetDiskFreeSpaceExW(root, &a, &t, &f)) continue;
        d.total = t.QuadPart, d.freeB = f.QuadPart;
        GetVolumeInformationW(root, label, 64, nullptr, nullptr, nullptr, fs, 32);
        d.label = label, d.fs = fs;
        g_drives.push_back(d);
    }
}

void drawHome() {
    const float gap = S(14), cw = S(300), ch = S(108);
    int cols = std::clamp((int)((g_w - S(60)) / (cw + gap)), 1, 3);
    int n = (int)g_drives.size() + 1;
    if (n < cols) cols = n;
    float gw = cols * cw + (cols - 1) * gap, x0 = std::round((g_w - gw) / 2);
    int rows = (n + cols - 1) / cols;
    float gh = rows * (ch + gap), y = std::round((std::max)(S(24), (g_h - gh - S(150)) / 2));
    text(tr(S_TITLE), g_fBig, {x0, y, gw, S(44)}, g_th.text);
    text(g_error.empty() ? std::wstring(tr(S_PICK)) : g_error, g_fText, {x0, y + S(46), gw, S(22)}, g_error.empty() ? g_th.dim : g_th.warn);
    y += S(86);
    for (int k = 0; k < n; k++) {
        Box b{x0 + (k % cols) * (cw + gap), y + (k / cols) * (ch + gap), cw, ch};
        fill(g_rt, b, hotBtn() ? g_th.hover : g_th.panel, S(10));
        stroke(g_rt, b, hotBtn() ? g_th.accent : g_th.line, S(1), S(10));
        if (k == n - 1) {
            text(L"\uE8D5", g_fIcon, {b.x, b.y + S(26), b.w, S(24)}, g_th.accent, CENTER);
            text(tr(S_PICK_FOLDER), g_fBold, {b.x, b.y + S(54), b.w, S(24)}, g_th.text, CENTER);
            g_btns.push_back({b, A_FOLDER, 0});
            break;
        }
        const Drive& d = g_drives[k];
        float in = S(16);
        std::wstring title = std::wstring(1, d.letter) + L":";
        text(title, g_fTitle, {b.x + in, b.y + S(12), S(34), S(26)}, g_th.text);
        text(d.label.empty() ? std::wstring(tr(S_LOCAL_DISK)) : d.label, g_fText, {b.x + in + S(34), b.y + S(12), b.w - S(130), S(26)}, g_th.dim);
        text(d.fs, g_fSmall, {b.x + b.w - S(76), b.y + S(12), S(60), S(26)}, g_th.dim, RIGHT);
        if (d.total) {
            float part = (float)((double)(d.total - d.freeB) / d.total);
            Box bar{b.x + in, b.y + S(50), b.w - 2 * in, S(10)};
            fill(g_rt, bar, g_th.line, S(5));
            fill(g_rt, {bar.x, bar.y, (std::max)(S(10), bar.w * part), bar.h}, part > .9f ? ColorF(KIND_COLOR[K_PROGRAM]) : g_th.accent, S(5));
            text(tr(S_FREE_OF, fmtSize(d.freeB), fmtSize(d.total)), g_fSmall, {b.x + in, b.y + S(70), b.w - 2 * in, S(22)}, g_th.dim);
        }
        g_btns.push_back({b, A_DRIVE, (u32)k});
    }
    y += gh + S(8);
    if (!g_elevated) {
        float w = buttonWidth(tr(S_RESTART_ADMIN));
        button({x0, y, w, S(34)}, L"\uEA18", tr(S_RESTART_ADMIN), A_FAST);
        text(tr(S_ADMIN_HINT), g_fSmall, {x0 + w + S(12), y, gw - w - S(12), S(34)}, g_th.dim);
    }
}

void drawScanning() {
    Progress& p = g_job->p;
    float w = (std::min)(S(460), g_w - S(40)), x = std::round((g_w - w) / 2), y = std::round(g_h / 2 - S(90));
    u64 done = p.done ? p.done : p.bytes, total = p.total;
    float part = total ? (std::min)(1.f, (float)((double)done / total)) : 0;
    text(g_job->root, g_fTitle, {x, y, w, S(28)}, g_th.dim, CENTER);
    text(fmtCount(p.files), g_fBig, {x, y + S(32), w, S(46)}, g_th.text, CENTER);
    text(total && part >= 1 ? tr(S_BUILDING) : tr(S_COUNTING), g_fText, {x, y + S(78), w, S(24)}, g_th.dim, CENTER);
    Box bar{x, y + S(114), w, S(8)};
    fill(g_rt, bar, g_th.line, S(4));
    if (total) fill(g_rt, {x, bar.y, (std::max)(S(8), w * part), bar.h}, g_th.accent, S(4));
    else {
        // Unknown total for a folder: a moving segment instead of a made-up percentage.
        float seg = w * .25f, t = (float)(.5 - .5 * std::cos(now() * 2.2));
        fill(g_rt, {x + (w - seg) * t, bar.y, seg, bar.h}, g_th.accent, S(4));
    }
    float bw = buttonWidth(tr(S_CANCEL));
    button({std::round(x + (w - bw) / 2), y + S(144), bw, S(34)}, L"\uE711", tr(S_CANCEL), A_CANCEL);
}

void paint() {
    if (!ensureTarget()) return;
    if (g_screen == VIEW && g_mapDirty) {
        drop(g_anim.old);
        renderMap();
    }
    g_btns.clear();
    g_rt->BeginDraw();
    g_rt->Clear(g_th.bg);
    if (g_screen == HOME) drawHome();
    else if (g_screen == SCANNING) drawScanning();
    else {
        drawTop();
        drawList();
        drawMap();
        drawBottom();
        drawTip();
    }
    if (g_rt->EndDraw() == D2DERR_RECREATE_TARGET) {
        discardTarget();
        redraw();
    }
}

// ---- actions ----

void setScreen(Screen s) {
    g_screen = s;
    g_hotBtn = g_hot = g_hotRow = -1;
    drop(g_anim.old);
    ShowWindow(g_edit, s == VIEW ? SW_SHOW : SW_HIDE);
    if (s != VIEW) SetFocus(g_wnd);
    if (s == SCANNING) SetTimer(g_wnd, T_SCAN, 33, nullptr);
    else KillTimer(g_wnd, T_SCAN);
    if (s == HOME) loadDrives();
    redraw();
}

DWORD WINAPI scanThread(void* p) {
    auto j = (ScanJob*)p;
    j->ok = scan(j->root, j->tree, j->p);
    PostMessageW(g_wnd, WM_SCANNED, 0, (LPARAM)j);
    return 0;
}

void startScan(const std::wstring& root) {
    if (g_job) g_job->p.cancel = true;      // freed when its thread reports back
    if (isNetworkPath(root)) {
        g_job = nullptr;
        g_error = tr(S_NET_BLOCKED, APP);
        setScreen(HOME);
        return;
    }
    g_error.clear();
    g_job = new ScanJob;
    g_job->root = root;
    if (HANDLE h = CreateThread(nullptr, 0, scanThread, g_job, 0, nullptr)) CloseHandle(h);
    setScreen(SCANNING);
}

void scanDone(ScanJob* j) {
    if (j != g_job) {
        delete j;
        return;
    }
    g_job = nullptr;
    if (j->ok) {
        g_tree = std::move(j->tree);
        g_view = 0, g_sel = NONE, g_scroll = 0, g_kind = -1, g_searching = false;
        g_tree.nodes[0].flags |= F_OPEN;
        memset(g_kindSize, 0, sizeof g_kindSize);
        for (const Node& n : g_tree.nodes) if (!(n.flags & F_DIR)) g_kindSize[n.kind] += n.size;
        g_mapDirty = true;
        SetWindowTextW(g_edit, L"");
        SetWindowTextW(g_wnd, (g_tree.root + L" — " + APP).c_str());
        rebuildRows();
        setScreen(VIEW);
    } else {
        g_error = tr(S_READ_FAIL, j->root);
        setScreen(HOME);
    }
    delete j;
}

void goHome() {
    if (g_job) {
        g_job->p.cancel = true;
        g_job = nullptr;
    }
    g_error.clear();
    SetWindowTextW(g_wnd, APP);
    setScreen(HOME);
}

void goUp() {
    if (g_view) setView(g_tree.nodes[g_view].parent);
}

void zoomTo(u32 i) {
    if (!(g_tree.nodes[i].flags & F_DIR)) i = g_tree.nodes[i].parent;
    setView(i);
}

// Things that must never be recycled from here.
bool isProtected(u32 i) {
    if (i == 0) return true;
    for (u32 p = i; p; p = g_tree.nodes[p].parent) if (g_tree.nodes[p].flags & F_META) return true;
    wchar_t win[MAX_PATH];
    UINT n = GetWindowsDirectoryW(win, MAX_PATH);
    std::wstring s = g_tree.path(i);
    // Blocks Windows itself, everything in it, and any folder that contains it.
    size_t k = (std::min)(s.size(), (size_t)n);
    if (_wcsnicmp(s.c_str(), win, k) == 0 && (s.size() == n || (s.size() > n ? s[n] : win[s.size()]) == L'\\')) return true;
    size_t cut = g_tree.root.size() == 3 ? 3 : 0;
    return cut && _wcsnicmp(s.c_str() + cut, L"System Volume Information", 25) == 0;
}

void recycle(u32 i) {
    if (i == NONE || g_busy) return;
    g_busy = true;
    if (isProtected(i)) {
        TaskDialog(g_wnd, nullptr, APP, tr(S_SYSTEM_ITEM), tr(S_SYSTEM_BODY), TDCBF_CLOSE_BUTTON, TD_SHIELD_ICON, nullptr);
        g_busy = false;
        return;
    }
    const Node& n = g_tree.nodes[i];
    std::wstring path = g_tree.path(i), body = path + L"\n\n" + fmtSize(n.size);
    if (n.flags & F_DIR) body += std::wstring(L"  ·  ") + tr(S_FILES) + L": " + fmtCount(n.files);
    body += std::wstring(L"\n") + tr(S_SPACE_LATER);
    TASKDIALOG_BUTTON b[] = {{IDYES, tr(S_TO_BIN)}, {IDCANCEL, tr(S_CANCEL)}};
    TASKDIALOGCONFIG c{sizeof c};
    c.hwndParent = g_wnd;
    c.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    c.pszWindowTitle = APP;
    c.pszMainIcon = TD_WARNING_ICON;
    c.pszMainInstruction = tr(S_RECYCLE_ASK);
    c.pszContent = body.c_str();
    c.pButtons = b;
    c.cButtons = 2;
    c.nDefaultButton = IDCANCEL;
    int hit = 0;
    if (SUCCEEDED(TaskDialogIndirect(&c, &hit, nullptr, nullptr)) && hit == IDYES) {
        if (recycleItem(g_wnd, path)) {
            u32 parent = n.parent;
            for (u32 k = i, end = (u32)g_tree.nodes.size(); k < end; k++) {
                const Node& x = g_tree.nodes[k];
                if (!(x.flags & F_DIR) && x.size && g_tree.inside(k, i)) g_kindSize[x.kind] -= x.size;
            }
            g_tree.remove(i);
            if (g_tree.inside(g_view, i)) g_view = parent;
            g_sel = NONE;
            g_mapDirty = true;
            rebuildRows();
        } else {
            TaskDialog(g_wnd, nullptr, APP, tr(S_RECYCLE_FAIL), path.c_str(), TDCBF_CLOSE_BUTTON, TD_ERROR_ICON, nullptr);
        }
    }
    g_busy = false;
    redraw();
}

void command(int c, u32 i) {
    if (i == NONE || g_screen != VIEW) return;
    switch (c) {
    case C_OPEN: openItem(g_wnd, g_tree.path(i)); break;
    case C_REVEAL: revealItem(g_wnd, g_tree.path(i)); break;
    case C_COPY: copyText(g_wnd, g_tree.path(i)); break;
    case C_ZOOM: zoomTo(i); break;
    case C_RECYCLE: recycle(i); break;
    }
}

void contextMenu(u32 i, POINT screen) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, 0, C_ZOOM, tr(S_M_ZOOM));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, 0, C_OPEN, tr(S_M_OPEN));
    AppendMenuW(m, 0, C_REVEAL, tr(S_M_REVEAL));
    AppendMenuW(m, 0, C_COPY, (std::wstring(tr(S_M_COPY)) + L"\tCtrl+C").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, isProtected(i) ? MF_GRAYED : 0, C_RECYCLE, (std::wstring(tr(S_M_RECYCLE)) + L"\tDel").c_str());
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (c) command(c, i);
}

void press(Btn b) {
    switch (b.act) {
    case A_HOME: case A_CANCEL: goHome(); break;
    case A_RESCAN: startScan(std::wstring(g_tree.root)); break;
    case A_UP: goUp(); break;
    case A_FAST:
        if (restartElevated(g_wnd, g_screen == VIEW ? g_tree.root : L"")) DestroyWindow(g_wnd);
        break;
    case A_FOLDER: {
        std::wstring p;
        if (pickFolder(g_wnd, p)) startScan(p);
        break;
    }
    case A_DRIVE: startScan(std::wstring(1, g_drives[b.arg].letter) + L":\\"); break;
    case A_CRUMB: setView(b.arg); break;
    case A_KIND:
        g_kind = g_kind == (int)b.arg ? -1 : (int)b.arg;
        g_mapDirty = true;
        redraw();
        break;
    }
}

// ---- input ----

int rowAt(float x, float y) {
    Box l = listBox();
    if (x >= l.w - S(12) || y < l.y + listHead() || y >= l.y + l.h) return -1;
    int k = (int)((y - l.y - listHead() + g_scroll) / rowH());
    return k >= 0 && k < (int)g_rows.size() ? k : -1;
}
int mapAt(float x, float y) {
    Box m = mapBox();
    if (!m.has(x, y) || g_anim.old) return -1;
    for (size_t k = g_items.size(); k--;) if (g_items[k].r.has(x - m.x, y - m.y)) return (int)k;
    return -1;
}
bool onSplit(float x, float y) {
    Box l = listBox();
    return g_screen == VIEW && y >= l.y && y < l.y + l.h && x >= l.w - S(1) && x < l.w + S(6);
}

void mouseMove(float x, float y) {
    g_mx = x, g_my = y;
    if (g_dragSplit) {
        g_split = x / g_w;
        g_mapDirty = true;
        redraw();
        return;
    }
    if (g_dragBar) {
        Box l = listBox(), t = barThumb();
        g_scroll = (y - g_barGrab - l.y - listHead()) / (std::max)(1.f, listView() - t.h) * maxScroll();
        clampScroll();
        redraw();
        return;
    }
    int b = -1;
    for (size_t k = 0; k < g_btns.size(); k++) if (g_btns[k].r.has(x, y)) b = (int)k;
    int row = -1, hot = -1;
    if (g_screen == VIEW && b < 0) row = rowAt(x, y), hot = mapAt(x, y);
    bool bar = barThumb().w > 0 && x > listBox().w - S(14) && x < listBox().w;
    static bool wasBar;
    if (b != g_hotBtn || row != g_hotRow || hot != g_hot || hot >= 0 || bar != wasBar) redraw();
    g_hotBtn = b, g_hotRow = row, g_hot = hot, wasBar = bar;
}

void mouseDown(float x, float y, bool dbl) {
    SetFocus(g_wnd);
    mouseMove(x, y);
    if (g_hotBtn >= 0) {
        press(g_btns[g_hotBtn]);
        return;
    }
    if (g_screen != VIEW) return;
    if (onSplit(x, y)) {
        g_dragSplit = true;
        SetCapture(g_wnd);
        return;
    }
    Box l = listBox(), t = barThumb();
    if (t.w > 0 && x >= l.w - S(12) && x < l.w && y >= l.y + listHead()) {
        g_barGrab = t.has(t.x, y) ? y - t.y : t.h / 2;
        g_dragBar = true;
        SetCapture(g_wnd);
        mouseMove(x, y);
        return;
    }
    if (g_hotRow >= 0) {
        Row r = g_rows[g_hotRow];
        float cx = S(10) + (std::min)(r.depth * S(13), l.w * .4f);
        if (!g_searching && x >= cx - S(3) && x < cx + S(18)) toggle(r.node);
        else if (dbl) zoomTo(r.node);
        else selectFromList(r.node);
        return;
    }
    if (g_hot >= 0) {
        u32 i = g_items[g_hot].node;
        if (dbl) zoomTo(i);
        else selectFromMap(i);
    }
}

void mouseUp() {
    if (g_dragSplit || g_dragBar) {
        g_dragSplit = g_dragBar = false;
        ReleaseCapture();
        redraw();
    }
}

void rightClick(POINT p) {
    if (g_screen != VIEW) return;
    mouseMove((float)p.x, (float)p.y);
    u32 i = NONE;
    if (g_hotRow >= 0) selectFromList(i = g_rows[g_hotRow].node);
    else if (g_hot >= 0) selectFromMap(i = g_items[g_hot].node);
    if (i == NONE) return;
    UpdateWindow(g_wnd);
    ClientToScreen(g_wnd, &p);
    contextMenu(i, p);
}

void wheel(float x, float y, int delta) {
    if (g_screen != VIEW) return;
    if (x < listBox().w) {
        g_scroll -= delta / 120.f * rowH() * 3;
        clampScroll();
        mouseMove(x, y);
        redraw();
        return;
    }
    if (g_anim.old || !mapBox().has(x, y)) return;
    g_wheel += delta;
    if (abs(g_wheel) < 120) return;
    bool in = g_wheel > 0;
    g_wheel = 0;
    if (!in) {
        goUp();
        return;
    }
    int k = mapAt(x, y);
    if (k < 0) return;
    // Go one level deeper, towards the item under the cursor.
    u32 i = g_items[k].node;
    while (g_tree.nodes[i].parent != g_view) i = g_tree.nodes[i].parent;
    if (g_tree.nodes[i].flags & F_DIR) setView(i);
}

void moveSel(int d) {
    if (g_rows.empty()) return;
    int k = -1;
    for (size_t i = 0; i < g_rows.size(); i++) if (g_rows[i].node == g_sel) k = (int)i;
    k = std::clamp(k + d, 0, (int)g_rows.size() - 1);
    selectFromList(g_rows[k].node);
    scrollToSel();
}

void focusSearch() {
    SetFocus(g_edit);
    SendMessageW(g_edit, EM_SETSEL, 0, -1);
}

void keyDown(WPARAM k) {
    if (g_screen == SCANNING && k == VK_ESCAPE) goHome();
    if (g_screen != VIEW) return;
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    int page = (int)(listView() / rowH()) - 1;
    switch (k) {
    case VK_UP: moveSel(-1); break;
    case VK_DOWN: moveSel(1); break;
    case VK_PRIOR: moveSel(-page); break;
    case VK_NEXT: moveSel(page); break;
    case VK_HOME: moveSel(-(int)g_rows.size()); break;
    case VK_END: moveSel((int)g_rows.size()); break;
    case VK_RIGHT:
        if (g_sel != NONE && !(g_tree.nodes[g_sel].flags & F_OPEN)) toggle(g_sel);
        break;
    case VK_LEFT:
        if (g_sel == NONE) break;
        if (g_tree.nodes[g_sel].flags & F_OPEN) toggle(g_sel);
        else {
            selectFromList(g_tree.nodes[g_sel].parent);
            scrollToSel();
        }
        break;
    case VK_RETURN: if (g_sel != NONE) zoomTo(g_sel); break;
    case VK_BACK: goUp(); break;
    case VK_ESCAPE:
        if (g_searching) SetWindowTextW(g_edit, L"");
        else goUp();
        break;
    case VK_DELETE: recycle(g_sel); break;
    case VK_F5: startScan(std::wstring(g_tree.root)); break;
    case 'F': if (ctrl) focusSearch(); break;
    case 'C': if (ctrl) command(C_COPY, g_sel); break;
    }
}

LRESULT CALLBACK editProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN) {
        if (w == VK_ESCAPE) {
            SetWindowTextW(h, L"");
            SetFocus(g_wnd);
            return 0;
        }
        if (w == VK_RETURN || w == VK_DOWN) {
            SetFocus(g_wnd);
            if (w == VK_DOWN) moveSel(1);
            return 0;
        }
        if (w == VK_F5) return SendMessageW(g_wnd, m, w, l);
    }
    if (m == WM_CHAR && (w == VK_ESCAPE || w == VK_RETURN)) return 0;   // no beep
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS) redraw();
    return CallWindowProcW(g_editProc, h, m, w, l);
}

// ---- window ----

COLORREF gdi(ColorF c) { return RGB((int)(c.r * 255 + .5f), (int)(c.g * 255 + .5f), (int)(c.b * 255 + .5f)); }

void applyTheme() {
    DWORD light = 0, n = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &n);
    g_dark = !light;
    g_th = g_dark ? DARK : LIGHT;
    BOOL d = g_dark;
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &d, sizeof d);
    COLORREF cap = gdi(g_th.bg);
    DwmSetWindowAttribute(g_wnd, 35 /* DWMWA_CAPTION_COLOR, Windows 11 */, &cap, sizeof cap);
    if (g_editBrush) DeleteObject(g_editBrush);
    g_editBrush = CreateSolidBrush(gdi(g_th.panel));
    InvalidateRect(g_edit, nullptr, TRUE);
    g_mapDirty = true;
    redraw();
}

void placeEdit() {
    Box s = searchBox();
    int h = (int)S(20);
    MoveWindow(g_edit, (int)(s.x + S(30)), (int)(s.y + (s.h - h) / 2), (int)(s.w - S(38)), h, TRUE);
}

// GetDpiForWindow appeared in Windows 10 1607; the first releases only have the system DPI.
UINT windowDpi(HWND h) {
    static const auto get = (UINT(WINAPI*)(HWND))(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (get && h) return get(h);
    HDC dc = GetDC(nullptr);
    UINT dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    return dpi;
}

// Takes the display language of Windows; numbers follow the regional settings.
void chooseLanguage(const wchar_t* forced) {
    wchar_t list[512] = L"";
    ULONG count = 0, size = 510;
    if (forced) wcsncpy_s(list, 510, forced, _TRUNCATE);
    else if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, list, &size)) list[0] = 0;
    // Entries look like "uk-UA", ordered by preference and separated by zeros.
    const wchar_t* const* found = nullptr;
    for (const wchar_t* p = list; *p && !found; p += wcslen(p) + 1)
        for (const Lang& l : LANGS)
            if (!_wcsnicmp(p, l.code, 2) && (!p[2] || p[2] == L'-')) found = l.text;
    if (found) g_text = found;
    for (int i = 0; i < 6; i++) g_fmt.unit[i] = tr(S_UNIT_B + i);
    wchar_t sep[8];
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, sep, 8)) g_fmt.decimal = sep[0];
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STHOUSAND, sep, 8) && sep[0]) g_fmt.group = sep[0] == L' ' ? L'\u00A0' : sep[0];
}

LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    float x = (float)GET_X_LPARAM(l), y = (float)GET_Y_LPARAM(l);
    switch (m) {
    case WM_CREATE:
        g_wnd = h;
        g_s = windowDpi(h) / 96.f;
        g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 0, 0, h, (HMENU)1, nullptr, nullptr);
        SendMessageW(g_edit, EM_SETLIMITTEXT, 200, 0);
        SendMessageW(g_edit, EM_SETCUEBANNER, TRUE, (LPARAM)(std::wstring(tr(S_SEARCH)) + L" (Ctrl+F)").c_str());
        g_editProc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)editProc);
        makeFonts();
        applyTheme();
        return 0;
    case WM_SIZE:
        if (w == SIZE_MINIMIZED) return 0;
        g_w = LOWORD(l), g_h = HIWORD(l);
        if (g_rt) g_rt->Resize(D2D1::SizeU(g_w, g_h));
        g_mapDirty = true;
        clampScroll();
        placeEdit();
        redraw();
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO*)l)->ptMinTrackSize = {(LONG)S(760), (LONG)S(480)};
        return 0;
    case WM_DPICHANGED: {
        g_s = HIWORD(w) / 96.f;
        makeFonts();
        auto r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        placeEdit();
        g_mapDirty = true;
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (l && !lstrcmpW((LPCWSTR)l, L"ImmersiveColorSet")) applyTheme();
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        // Validate first, so that redraw() from inside paint() keeps an animation going.
        EndPaint(h, &ps);
        paint();
        return 0;
    }
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w, gdi(g_th.text));
        SetBkColor((HDC)w, gdi(g_th.panel));
        return (LRESULT)g_editBrush;
    case WM_COMMAND:
        if (LOWORD(w) == 1 && HIWORD(w) == EN_CHANGE && g_screen == VIEW) SetTimer(h, T_SEARCH, 120, nullptr);
        return 0;
    case WM_TIMER:
        if (w == T_SCAN) redraw();
        if (w == T_SEARCH) {
            KillTimer(h, T_SEARCH);
            if (g_screen == VIEW) runSearch();
        }
        return 0;
    case WM_SCANNED: scanDone((ScanJob*)l); return 0;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        mouseMove(x, y);
        return 0;
    }
    case WM_MOUSELEAVE: mouseMove(-1, -1); redraw(); return 0;
    case WM_LBUTTONDOWN: if (!g_busy) mouseDown(x, y, false); return 0;
    case WM_LBUTTONDBLCLK: if (!g_busy) mouseDown(x, y, true); return 0;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED: mouseUp(); return 0;
    case WM_RBUTTONUP: if (!g_busy) rightClick({(LONG)x, (LONG)y}); return 0;
    case WM_XBUTTONUP: if (g_screen == VIEW && !g_busy && GET_XBUTTON_WPARAM(w) == XBUTTON1) goUp(); return TRUE;
    case WM_MOUSEWHEEL: {
        POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(h, &p);
        if (!g_busy) wheel((float)p.x, (float)p.y, GET_WHEEL_DELTA_WPARAM(w));
        return 0;
    }
    case WM_KEYDOWN: if (!g_busy) keyDown(w); return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT && (HWND)w == h) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(h, &p);
            bool split = g_dragSplit || onSplit((float)p.x, (float)p.y);
            SetCursor(LoadCursorW(nullptr, split ? IDC_SIZEWE : g_hotBtn >= 0 ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
}

// These DLLs are loaded on first use, and only from System32. The linker flag that does the
// same (DEPENDENTLOADFLAG) is ignored by Windows 10 before 1607.
static FARPROC WINAPI systemOnly(unsigned note, DelayLoadInfo* info) {
    return note == dliNotePreLoadLibrary ? (FARPROC)LoadLibraryExA(info->szDll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) : nullptr;
}
extern "C" const PfnDliHook __pfnDliNotifyHook2 = systemOnly;

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    SetErrorMode(SEM_FAILCRITICALERRORS);
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
    SetDllDirectoryW(L"");      // also keeps the current folder out of later DLL searches
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d))) return 1;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw))) return 1;
    g_elevated = isElevated();
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring target;
    const wchar_t* lang = nullptr;
    for (int i = 1; argv && i < argc; i++) {
        if (!wcsncmp(argv[i], L"--lang=", 7)) lang = argv[i] + 7;
        else target = argv[i];
    }
    chooseLanguage(lang);

    WNDCLASSEXW c{sizeof c};
    c.style = CS_DBLCLKS;
    c.lpfnWndProc = wndProc;
    c.hInstance = inst;
    c.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    c.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    c.lpszClassName = L"SizeTilesWindow";
    RegisterClassExW(&c);
    float s = windowDpi(nullptr) / 96.f;
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int ww = (std::min)((int)(1280 * s), (int)(wa.right - wa.left)), wh = (std::min)((int)(800 * s), (int)(wa.bottom - wa.top));
    HWND w = CreateWindowExW(0, c.lpszClassName, APP, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, wa.left + (wa.right - wa.left - ww) / 2,
                             wa.top + (wa.bottom - wa.top - wh) / 2, ww, wh, nullptr, nullptr, inst, nullptr);
    if (!w) return 1;

    if (!target.empty()) {
        std::wstring p = target;
        // "D:\\" in quotes reaches us as D:" because the backslash escapes the quote.
        if (!p.empty() && p.back() == L'"') p.back() = L'\\';
        if (p.size() == 2 && p[1] == L':') p += L'\\';
        while (p.size() > 3 && p.back() == L'\\') p.pop_back();
        startScan(p);
    } else setScreen(HOME);
    LocalFree(argv);
    ShowWindow(w, show);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    // Scanner threads may still be unwinding after a cancel; do not wait for them.
    ExitProcess(0);
}
