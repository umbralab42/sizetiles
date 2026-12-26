#include "core.h"
#include <algorithm>

std::wstring Tree::name(u32 i) const {
    if (i == 0) return root;
    return std::wstring(names.data() + nodes[i].name, nodes[i].len);
}

std::wstring Tree::path(u32 i) const {
    std::vector<u32> chain;
    for (; i != 0; i = nodes[i].parent) chain.push_back(i);
    std::wstring s = root;
    for (size_t k = chain.size(); k--;) {
        if (s.empty() || s.back() != L'\\') s += L'\\';
        s.append(names.data() + nodes[chain[k]].name, nodes[chain[k]].len);
    }
    return s;
}

bool Tree::inside(u32 i, u32 ancestor) const {
    // Parents always precede their children in BFS order.
    while (i > ancestor) i = nodes[i].parent;
    return i == ancestor;
}

void Tree::remove(u32 i) {
    if (i == 0 || (nodes[i].flags & F_GONE)) return;
    u64 size = nodes[i].size;
    u32 files = nodes[i].files;
    for (u32 p = i;; p = nodes[p].parent) {
        nodes[p].size -= size;
        nodes[p].files -= files;
        if (p == 0) break;
    }
    nodes[i].flags |= F_GONE;
}

void build(std::vector<Raw>& r, Tree& t) {
    const u32 n = (u32)r.size();
    auto isChild = [&](u32 i) { return r[i].parent < n && (r[r[i].parent].flags & F_DIR); };

    // Children lists: kids of p are list[start[p] .. start[p + 1]).
    std::vector<u32> start((size_t)n + 2, 0), list(n);
    for (u32 i = 1; i < n; i++) if (isChild(i)) start[r[i].parent + 2]++;
    for (size_t i = 1; i < start.size(); i++) start[i] += start[i - 1];
    for (u32 i = 1; i < n; i++) if (isChild(i)) list[start[r[i].parent + 1]++] = i;

    // Walking from the root ignores orphans and parent cycles of a live MFT.
    std::vector<u32> order;
    order.reserve(n);
    order.push_back(0);
    for (size_t h = 0; h < order.size(); h++) {
        u32 i = order[h];
        for (u32 k = start[i]; k < start[i + 1]; k++) order.push_back(list[k]);
    }

    for (Raw& x : r) x.id = (x.flags & F_DIR) ? 0 : 1;
    for (size_t h = order.size(); h-- > 1;) {
        const Raw& x = r[order[h]];
        r[x.parent].size += x.size;
        r[x.parent].id += x.id;
    }
    for (u32 i = 0; i < n; i++)
        if (start[i + 1] - start[i] > 1)
            std::sort(list.begin() + start[i], list.begin() + start[i + 1], [&](u32 a, u32 b) {
                return r[a].size != r[b].size ? r[a].size > r[b].size : a < b;
            });

    t.nodes.clear();
    t.nodes.reserve(order.size());
    t.denied = 0;
    order.clear();
    order.push_back(0);
    auto emit = [&](u32 i, u32 parent) {
        const Raw& x = r[i];
        if (x.flags & F_DENIED) t.denied++;
        t.nodes.push_back({x.size, parent, 0, 0, x.name, (u32)x.id, x.len, x.flags, x.kind});
    };
    emit(0, 0);
    for (u32 h = 0; h < order.size(); h++) {
        u32 i = order[h];
        t.nodes[h].first = (u32)order.size();
        t.nodes[h].count = start[i + 1] - start[i];
        for (u32 k = start[i]; k < start[i + 1]; k++) {
            order.push_back(list[k]);
            emit(list[k], h);
        }
    }
    // A folder takes the kind of its largest item, so tiny folders still get a useful color.
    for (size_t i = t.nodes.size(); i--;) {
        Node& x = t.nodes[i];
        if ((x.flags & F_DIR) && x.count) x.kind = t.nodes[x.first].kind;
    }
}

void dropHardlinks(std::vector<Raw>& r) {
    struct Ref { u64 id; u32 i; };
    std::vector<Ref> v;
    v.reserve(r.size());
    for (u32 i = 0; i < r.size(); i++)
        if (!(r[i].flags & F_DIR) && r[i].id && r[i].id != ~0ull) v.push_back({r[i].id, i});
    std::sort(v.begin(), v.end(), [](const Ref& a, const Ref& b) { return a.id != b.id ? a.id < b.id : a.i < b.i; });
    for (size_t k = 1; k < v.size(); k++)
        if (v[k].id == v[k - 1].id) {
            r[v[k].i].size = 0;
            r[v[k].i].flags |= F_HARD;
        }
}

namespace {
struct Ext { u64 key; Kind kind; };

constexpr u64 pack(const char* s) {
    u64 k = 0;
    while (*s) k = k << 8 | (u8)*s++;
    return k;
}

struct ExtTable {
    std::vector<Ext> v;
    void add(Kind k, std::initializer_list<const char*> list) {
        for (auto s : list) v.push_back({pack(s), k});
    }
    ExtTable() {
        add(K_VIDEO, {"mp4", "mkv", "avi", "mov", "wmv", "webm", "m4v", "mpg", "mpeg", "ts", "m2ts", "flv", "vob", "3gp", "mts", "braw", "mxf"});
        add(K_IMAGE, {"jpg", "jpeg", "png", "gif", "bmp", "webp", "tif", "tiff", "heic", "avif", "psd", "psb", "svg", "ico", "raw", "cr2", "cr3", "nef", "arw", "dng", "tga", "dds", "exr", "hdr", "kra", "xcf", "ai", "blp"});
        add(K_AUDIO, {"mp3", "flac", "wav", "ogg", "m4a", "aac", "wma", "opus", "aiff", "ape", "mid", "wem", "bnk"});
        add(K_ARCHIVE, {"zip", "rar", "7z", "gz", "tar", "xz", "bz2", "zst", "cab", "iso", "img", "wim", "esd", "tgz", "lz4", "apk", "jar", "whl", "nupkg", "conda", "crate"});
        add(K_DOC, {"pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt", "ods", "rtf", "txt", "md", "epub", "fb2", "djvu", "mobi", "csv", "chm", "ttf", "ttc", "otf", "log"});
        add(K_CODE, {"c", "cc", "cpp", "h", "hpp", "cs", "js", "mjs", "cjs", "tsx", "jsx", "py", "pyc", "pyi", "rs", "go", "java", "kt", "swift", "rb", "php", "lua", "sh", "ps1", "bat", "cmd", "html", "css", "scss", "json", "xml", "yml", "yaml", "toml", "sql", "map", "vue", "gd", "obj", "o", "lib", "a", "pdb", "ilk", "rlib", "rmeta", "class"});
        add(K_PROGRAM, {"exe", "dll", "sys", "msi", "msix", "appx", "msp", "msu", "ocx", "drv", "scr", "mui", "cat", "node", "pyd", "so", "cpl", "efi", "winmd"});
        add(K_DATA, {"gguf", "ggml", "onnx", "pt", "pth", "ckpt", "bin", "dat", "db", "sqlite", "sqlite3", "mdb", "accdb", "vhd", "vhdx", "vmdk", "vdi", "qcow2", "pak", "ucas", "utoc", "vpk", "bsa", "ba2", "archive", "assets", "ress", "bundle", "wad", "npz", "npy", "parquet", "h5", "pack", "idx", "bak", "blob", "edb", "etl", "evtx", "dmp", "pck", "rpf", "forge", "tflite", "cas", "toc", "sb", "rpak", "upk", "xnb", "big", "gcf", "psarc"});
        std::sort(v.begin(), v.end(), [](const Ext& a, const Ext& b) { return a.key < b.key; });
    }
};
const ExtTable g_ext;
}

Kind kindOf(const wchar_t* s, size_t len) {
    u64 key = 0;
    size_t i = len, n = 0;
    while (i && s[i - 1] != L'.') {
        i--;
        n++;
    }
    if (!i || !n) return K_OTHER;
    if (n == 11 && _wcsnicmp(s + i, L"safetensors", 11) == 0) return K_DATA;
    if (n > 8) return K_OTHER;
    for (; i < len; i++) {
        wchar_t c = s[i];
        if (c >= L'A' && c <= L'Z') c += 32;
        if (c > 127) return K_OTHER;
        key = key << 8 | (u8)c;
    }
    auto it = std::lower_bound(g_ext.v.begin(), g_ext.v.end(), key, [](const Ext& e, u64 k) { return e.key < k; });
    return it != g_ext.v.end() && it->key == key ? it->kind : K_OTHER;
}

Format g_fmt;

std::wstring fmtNumber(double v, int digits) {
    wchar_t s[48];
    swprintf_s(s, L"%.*f", digits, v);
    for (wchar_t* c = s; *c; c++) if (*c == L'.') *c = g_fmt.decimal;
    return s;
}

std::wstring fmtSize(u64 b) {
    double v = (double)b;
    int u = 0;
    while (v >= (u ? 999.5 : 1023.5) && u < 5) v /= 1024, u++;
    return fmtNumber(v, !u ? 0 : v < 9.995 ? 2 : v < 99.95 ? 1 : 0) + L" " + g_fmt.unit[u];
}

std::wstring fmtCount(u64 n) {
    wchar_t s[32];
    swprintf_s(s, L"%llu", n);
    std::wstring r = s;
    for (int i = (int)r.size() - 3; i > 0; i -= 3) r.insert(i, 1, g_fmt.group);
    return r;
}

u32 cpuCount() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1;
}

namespace {
struct Start { void (*fn)(void*); void* ctx; };
DWORD WINAPI threadMain(void* p) {
    auto s = (Start*)p;
    s->fn(s->ctx);
    return 0;
}
}

void runThreads(u32 n, void (*fn)(void*), void* ctx) {
    Start s{fn, ctx};
    std::vector<HANDLE> h;
    for (u32 i = 1; i < n; i++)
        if (HANDLE t = CreateThread(nullptr, 0, threadMain, &s, 0, nullptr)) h.push_back(t);
    fn(ctx);
    for (HANDLE t : h) {
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
    }
}

bool isNetworkPath(const std::wstring& p) {
    auto slash = [](wchar_t c) { return c == L'\\' || c == L'/'; };
    // Checked by text first: merely opening \\server would already contact it.
    if (p.size() >= 2 && slash(p[0]) && slash(p[1])) return true;
    if (p.size() < 2 || p[1] != L':') return false;
    const wchar_t drive[] = {p[0], L':', L'\\', 0};
    if (GetDriveTypeW(drive) == DRIVE_REMOTE) return true;
    // Opening the link itself, not its target, keeps this check offline.
    for (size_t i = 3; i <= p.size(); i++) {
        if (i < p.size() && !slash(p[i])) continue;
        WIN32_FIND_DATAW d;
        std::wstring part = p.substr(0, i);
        if (part.size() <= 3) continue;
        HANDLE h = FindFirstFileExW(part.c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr, 0);
        if (h == INVALID_HANDLE_VALUE) return false;
        FindClose(h);
        // Junctions can only point to local volumes; symbolic links can point anywhere.
        if ((d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && d.dwReserved0 == IO_REPARSE_TAG_SYMLINK) return true;
    }
    return false;
}

bool scan(const std::wstring& root, Tree& t, Progress& p) {
    if (isNetworkPath(root)) return false;
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    t.root = root;
    bool volume = root.size() == 3 && root[1] == L':';
    if (volume) {
        ULARGE_INTEGER avail, total, freeB;
        if (GetDiskFreeSpaceExW(root.c_str(), &avail, &total, &freeB)) t.volumeUsed = total.QuadPart - freeB.QuadPart;
    }
    bool ok = volume && scanMft(root[0], t, p);
    if (!ok && !p.cancel) {
        p.files = p.bytes = p.done = p.total = 0;
        ok = scanWalk(root, t, p);
    }
    QueryPerformanceCounter(&b);
    t.seconds = double(b.QuadPart - a.QuadPart) / f.QuadPart;
    return ok && !p.cancel;
}
