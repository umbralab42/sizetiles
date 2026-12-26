// dvtests            - run all tests
// dvtests bench C:\  - time a real scan
#include "../src/core.h"
#include "../src/mft.h"
#include "../src/treemap.h"
#include <cmath>
#include <cstdio>

static int g_fail, g_checks;
#define CHECK(c) (g_checks++, (c) ? 0 : (g_fail++, printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c)))

static u32 add(std::vector<Raw>& r, std::vector<wchar_t>& names, u32 parent, const wchar_t* name, u64 size, u8 flags = 0) {
    Raw x;
    x.parent = parent, x.size = size, x.flags = flags;
    x.name = (u32)names.size(), x.len = (u16)wcslen(name);
    names.insert(names.end(), name, name + x.len);
    x.kind = kindOf(name, x.len);
    r.push_back(x);
    return (u32)r.size() - 1;
}

static u32 find(const Tree& t, const wchar_t* path) {
    for (u32 i = 0; i < t.nodes.size(); i++) if (t.path(i) == path) return i;
    return NONE;
}

static void testBuild() {
    Tree t;
    t.root = L"X:\\";
    std::vector<Raw> r;
    add(r, t.names, NONE, L"", 0, F_DIR);
    // The child comes before its parent on purpose.
    add(r, t.names, 3, L"movie.mkv", 700);
    add(r, t.names, 0, L"a.txt", 50);
    add(r, t.names, 0, L"sub", 10, F_DIR);
    add(r, t.names, 999, L"orphan", 1000);
    add(r, t.names, 6, L"loop1", 0, F_DIR);
    add(r, t.names, 5, L"loop2", 0, F_DIR);
    add(r, t.names, 2, L"childOfFile", 5);
    build(r, t);
    CHECK(t.nodes.size() == 4);
    CHECK(t.nodes[0].size == 760 && t.nodes[0].files == 2);
    CHECK(t.path(1) == L"X:\\sub" && t.nodes[1].size == 710);
    CHECK(t.nodes[1].kind == K_VIDEO);
    u32 m = find(t, L"X:\\sub\\movie.mkv");
    CHECK(m != NONE && t.inside(m, 1) && t.inside(m, 0) && !t.inside(2, 1));
    t.remove(m);
    t.remove(m);
    CHECK(t.nodes[0].size == 60 && t.nodes[1].size == 10 && t.nodes[0].files == 1);
}

static void testFormat() {
    CHECK(fmtSize(0) == L"0 B");
    CHECK(fmtSize(1536) == L"1.50 KB");
    CHECK(fmtSize(1023 * 1024) == L"1.00 MB");
    CHECK(fmtSize(5ull << 40) == L"5.00 TB");
    CHECK(fmtCount(1234567) == L"1,234,567");
    CHECK(fmtSize(1000) == L"1000 B");
    g_fmt = {L',', L'\u00A0', {L"o", L"Ko", L"Mo", L"Go", L"To", L"Po"}};
    CHECK(fmtSize(1536) == L"1,50 Ko" && fmtCount(12345) == L"12\u00A0345");
    g_fmt = {};
    CHECK(kindOf(L"A.MKV", 5) == K_VIDEO);
    CHECK(kindOf(L"x.safetensors", 13) == K_DATA);
    CHECK(kindOf(L"noext", 5) == K_OTHER && kindOf(L"dot.", 4) == K_OTHER);
}

template <class T> static void put(u8* p, T v) { memcpy(p, &v, sizeof v); }

static void testMftParsing() {
    // 0x21 0x18 0x34 0x56 is the textbook run; the second moves back by 16 clusters.
    const u8 runs[] = {0x21, 0x18, 0x34, 0x56, 0x11, 0x08, 0xF0, 0x01, 0x05, 0};
    std::vector<Run> v;
    CHECK(decodeRuns(runs, runs + sizeof runs, v) && v.size() == 3);
    CHECK(v[0].lcn == 0x5634 && v[0].clusters == 0x18);
    CHECK(v[1].lcn == 0x5624 && v[1].clusters == 8);
    CHECK(v[2].lcn == -1 && v[2].clusters == 5);
    v.clear();
    CHECK(!decodeRuns(runs, runs + 3, v));

    alignas(8) u8 rec[1024] = {};
    memcpy(rec, "FILE", 4);
    put<u16>(rec + 4, 0x30), put<u16>(rec + 6, 3);
    put<u16>(rec + 0x14, 0x38), put<u16>(rec + 0x16, 1);
    u32 o = 0x38;
    put<u32>(rec + o, 0x30), put<u32>(rec + o + 4, 0x68);
    put<u32>(rec + o + 0x10, 0x42 + 10), put<u16>(rec + o + 0x14, 0x18);
    put<u64>(rec + o + 0x18, 0x0007000000000005ull);
    rec[o + 0x18 + 0x40] = 5, rec[o + 0x18 + 0x41] = 1;
    memcpy(rec + o + 0x18 + 0x42, L"a.bin", 10);
    o += 0x68;
    put<u32>(rec + o, 0x80), put<u32>(rec + o + 4, 0x48), rec[o + 8] = 1;
    put<u64>(rec + o + 0x28, 1 << 20), put<u64>(rec + o + 0x40, 4096);
    u32 attr = o;
    o += 0x48;
    put<u32>(rec + o, 0xFFFFFFFF);
    put<u32>(rec + 0x18, o + 8);
    put<u16>(rec + 0x30, 0xABCD), put<u16>(rec + 0x32, 0x1111), put<u16>(rec + 0x34, 0x2222);
    put<u16>(rec + 510, 0xABCD), put<u16>(rec + 1022, 0xABCD);

    u8 torn[1024];
    memcpy(torn, rec, 1024);
    put<u16>(torn + 1022, 0x9999);
    CHECK(!applyFixup(torn, 1024));
    CHECK(applyFixup(rec, 1024) && rec[510] == 0x11 && rec[1022] == 0x22);
    Record r;
    CHECK(parseRecord(rec, 1024, r) && r.nameCount == 1 && !r.dir);
    CHECK(r.names[0].parent == 5 && std::wstring(r.names[0].text, r.names[0].len) == L"a.bin");
    CHECK(r.allocated == 1 << 20);
    put<u16>(rec + attr + 0x0C, 0x8000);    // sparse: real usage is a separate field
    CHECK(parseRecord(rec, 1024, r) && r.allocated == 4096);
    put<u64>(rec + attr + 0x10, 7);         // a later extent carries no sizes
    CHECK(parseRecord(rec, 1024, r) && r.allocated == 0);
    put<u32>(rec + attr + 4, 0xFFFFFF00);   // corrupt length must not run away
    CHECK(parseRecord(rec, 1024, r) && r.nameCount == 1);
}

// Random damage must never crash the parser. The record ends right before an
// inaccessible page, so reading even one byte past it is an immediate crash.
static void testFuzz(u32 rounds) {
    u32 x = 2463534242u;
    auto rnd = [&] { return x ^= x << 13, x ^= x >> 17, x ^= x << 5; };
    u32 parsed = 0;
    u8* page = (u8*)VirtualAlloc(nullptr, 8192, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD old;
    VirtualProtect(page + 4096, 4096, PAGE_NOACCESS, &old);
    u8* r = page + 4096 - 1024;
    for (u32 k = 0; k < rounds; k++) {
        memset(r, 0, 1024);
        memcpy(r, "FILE", 4);
        put<u16>(&r[4], 0x30), put<u16>(&r[6], 3), put<u16>(&r[0x14], 0x38), put<u16>(&r[0x16], 1), put<u32>(&r[0x18], 1024);
        const u32 types[] = {0x10, 0x20, 0x30, 0x80, 0xA0, 0xC0};
        for (u32 o = 0x38; o + 24 <= 1024;) {
            u32 len = 24 + rnd() % 200 / 8 * 8;
            if (o + len > 1024) len = 1024 - o;
            for (u32 i = 8; i < len; i++) r[o + i] = rnd() % 3 ? (u8)(rnd() % 80) : (u8)rnd();
            put<u32>(&r[o], types[rnd() % 6]), put<u32>(&r[o + 4], len);
            r[o + 8] = rnd() & 1, r[o + 9] = 0;
            o += len;
        }
        for (u32 i = rnd() % 6; i--;) r[4 + rnd() % 1020] = (u8)rnd();
        applyFixup(r, 1024);
        Record rec;
        std::vector<Run> runs;
        u64 sum = 0;
        if (parseRecord(r, 1024, rec)) {
            parsed++;
            for (int i = 0; i < rec.nameCount; i++) for (int c = 0; c < rec.names[i].len; c++) sum += rec.names[i].text[c];
        }
        dataRuns(r, 1024, runs);
        volatile u64 keep = sum;
        (void)keep;
    }
    CHECK(parsed > rounds / 2);
}

static void testNetworkBlock() {
    CHECK(isNetworkPath(L"\\\\server\\share"));
    CHECK(isNetworkPath(L"//server/share"));
    CHECK(isNetworkPath(L"\\\\?\\UNC\\server\\share"));
    CHECK(!isNetworkPath(L"C:\\"));
    CHECK(!isNetworkPath(L"C:\\Windows"));
    Tree t;
    Progress p;
    CHECK(!scan(L"\\\\127.0.0.1\\C$", t, p));
}

static void testTreemap() {
    Tree t;
    t.root = L"X:\\";
    std::vector<Raw> r;
    add(r, t.names, NONE, L"", 0, F_DIR);
    for (int d = 0; d < 8; d++) {
        u32 p = add(r, t.names, 0, L"dir", 0, F_DIR);
        for (int i = 0; i < 40; i++) add(r, t.names, p, L"f.dat", 1000 + (d * 7919 + i * 104729) % 90000);
    }
    add(r, t.names, 0, L"empty", 0);
    build(r, t);
    std::vector<Item> v;
    layoutMap(t, 0, {0, 0, 1000, 600}, {0, 0, 0}, v);
    double leaf = 0, worst = 0;
    bool inside = true, overlap = false, prop = true;
    std::vector<Box> boxes;
    for (Item& i : v) {
        inside &= i.r.x >= -.01 && i.r.y >= -.01 && i.r.x + i.r.w <= 1000.05 && i.r.y + i.r.h <= 600.05;
        if (!i.leaf) continue;
        double a = (double)i.r.w * i.r.h;
        leaf += a;
        prop &= fabs(a - t.nodes[i.node].size * 600000.0 / t.nodes[0].size) < 2;
        worst = max(worst, max(i.r.w / i.r.h, i.r.h / i.r.w));
        for (Box& b : boxes)
            overlap |= min(b.x + b.w, i.r.x + i.r.w) - max(b.x, i.r.x) > .05 && min(b.y + b.h, i.r.y + i.r.h) - max(b.y, i.r.y) > .05;
        boxes.push_back(i.r);
    }
    CHECK(boxes.size() == 320);
    CHECK(inside && !overlap && prop);
    CHECK(fabs(leaf - 600000) < 100);
    CHECK(worst < 8);
    layoutMap(t, 0, {0, 0, 0, 0}, {3, 18, 6}, v);
    CHECK(v.empty());
}

static void writeFile(const std::wstring& p, u32 n) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    std::vector<u8> b(n, 1);
    DWORD w;
    WriteFile(h, b.data(), n, &w, nullptr);
    CloseHandle(h);
}

static void testWalk() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring d = std::wstring(tmp) + L"dvtest" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(d.c_str(), nullptr);
    CreateDirectoryW((d + L"\\в середині").c_str(), nullptr);
    writeFile(d + L"\\one.bin", 100000);
    writeFile(d + L"\\в середині\\два.txt", 200000);
    CHECK(CreateHardLinkW((d + L"\\link.bin").c_str(), (d + L"\\one.bin").c_str(), nullptr));
    CHECK(_wsystem((L"mklink /J \"" + d + L"\\junction\" \"" + d + L"\\в середині\" >nul").c_str()) == 0);

    Tree t;
    Progress p;
    CHECK(scan(d, t, p));
    CHECK(t.nodes.size() == 6);
    CHECK(t.nodes[0].files == 3);
    CHECK(t.nodes[0].size >= 300000 && t.nodes[0].size < 330000);  // counted once each
    u32 j = find(t, (d + L"\\junction").c_str());
    CHECK(j != NONE && (t.nodes[j].flags & F_LINK) && t.nodes[j].count == 0);
    CHECK(find(t, (d + L"\\в середині\\два.txt").c_str()) != NONE);
    Tree none;
    Progress p2;
    CHECK(!scan(d + L"\\missing", none, p2));

    RemoveDirectoryW((d + L"\\junction").c_str());
    DeleteFileW((d + L"\\link.bin").c_str());
    DeleteFileW((d + L"\\one.bin").c_str());
    DeleteFileW((d + L"\\в середині\\два.txt").c_str());
    RemoveDirectoryW((d + L"\\в середині").c_str());
    RemoveDirectoryW(d.c_str());
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && !wcscmp(argv[1], L"bench")) {
        Tree t;
        Progress p;
        bool ok = scan(argv[2], t, p);
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        std::vector<Item> v;
        if (ok) layoutMap(t, 0, {0, 0, 1600, 1000}, {3, 18, 7}, v);
        QueryPerformanceCounter(&b);
        printf("ok=%d mft=%d time=%.2fs nodes=%zu files=%u size=%.2fGB used=%.2fGB denied=%u layout=%.1fms boxes=%zu\n", ok, t.mft, t.seconds,
               t.nodes.size(), ok ? t.nodes[0].files : 0, ok ? t.nodes[0].size / 1073741824.0 : 0, t.volumeUsed / 1073741824.0, t.denied,
               1000.0 * (b.QuadPart - a.QuadPart) / f.QuadPart, v.size());
        return !ok;
    }
    testBuild();
    testFormat();
    testMftParsing();
    testFuzz(argc > 1 ? 3000000 : 200000);
    testNetworkBlock();
    testTreemap();
    testWalk();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
}
