#include "mft.h"
#include <winioctl.h>
#include <algorithm>

namespace {
template <class T> T rd(const u8* p) {
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}
constexpr u64 REF = 0xFFFFFFFFFFFFull;  // low 48 bits: record number
constexpr u32 ROOT_REC = 5, BADCLUS_REC = 8, FIRST_USER_REC = 24;

// Calls fn(type, attribute, length) for every well-formed attribute of a record.
template <class Fn> void eachAttr(const u8* rec, u32 size, Fn fn) {
    u32 off = rd<u16>(rec + 0x14);
    u32 end = (std::min)(size, rd<u32>(rec + 0x18));
    while (off + 24 <= end) {
        u32 type = rd<u32>(rec + off), len = rd<u32>(rec + off + 4);
        if (type == 0xFFFFFFFF || len < 24 || len > end - off) break;
        fn(type, rec + off, len);
        off += len;
    }
}

// Content of a resident attribute, or null.
const u8* resident(const u8* a, u32 len, u32& n) {
    if (a[8]) return nullptr;
    n = rd<u32>(a + 0x10);
    u32 o = rd<u16>(a + 0x14);
    return o <= len && n <= len - o ? a + o : nullptr;
}
}

bool applyFixup(u8* rec, u32 size) {
    if (memcmp(rec, "FILE", 4)) return false;
    u32 off = rd<u16>(rec + 4), cnt = rd<u16>(rec + 6);
    if (cnt != size / 512 + 1 || off + cnt * 2 > size) return false;
    u16 seq = rd<u16>(rec + off);
    for (u32 i = 1; i < cnt; i++) {
        u8* tail = rec + i * 512 - 2;
        if (rd<u16>(tail) != seq) return false;
        memcpy(tail, rec + off + i * 2, 2);
    }
    return true;
}

bool parseRecord(const u8* rec, u32 size, Record& r) {
    u16 fl = rd<u16>(rec + 0x16);
    r.inUse = fl & 1;
    r.dir = (fl & 2) != 0;
    r.link = false;
    r.base = rd<u64>(rec + 0x20) & REF;
    r.allocated = 0;
    r.nameCount = 0;
    if (!r.inUse) return false;
    eachAttr(rec, size, [&](u32 type, const u8* a, u32 len) {
        u32 n;
        if (a[8]) {
            // Later extents of the same stream repeat no sizes, so count only the first.
            if (len < 0x40 || rd<u64>(a + 0x10) != 0) return;
            bool packed = rd<u16>(a + 0x0C) & 0x80FF;   // compressed or sparse
            r.allocated += packed && len >= 0x48 ? rd<u64>(a + 0x40) : rd<u64>(a + 0x28);
        } else if (type == 0x30) {
            const u8* c = resident(a, len, n);
            if (!c || n < 0x42 || 0x42u + c[0x40] * 2u > n || r.nameCount == 48) return;
            r.names[r.nameCount++] = {rd<u64>(c) & REF, (const wchar_t*)(c + 0x42), c[0x40], c[0x41]};
        } else if (type == 0xC0) {
            const u8* c = resident(a, len, n);
            if (c && n >= 4 && (rd<u32>(c) & 0x20000000)) r.link = true;   // name surrogate
        }
    });
    return true;
}

bool decodeRuns(const u8* p, const u8* end, std::vector<Run>& out) {
    long long lcn = 0;
    while (p < end && *p) {
        u32 nl = *p & 15, no = *p >> 4;
        p++;
        if (!nl || nl > 8 || no > 8 || (size_t)(end - p) < nl + no) return false;
        u64 cnt = 0;
        for (u32 i = 0; i < nl; i++) cnt |= (u64)p[i] << (8 * i);
        p += nl;
        if (!no) {
            out.push_back({-1, cnt});
            continue;
        }
        u64 d = p[no - 1] & 0x80 ? ~0ull : 0;
        for (u32 i = no; i--;) d = d << 8 | p[i];
        p += no;
        lcn += (long long)d;
        out.push_back({lcn, cnt});
    }
    return true;
}

bool dataRuns(const u8* rec, u32 size, std::vector<Run>& out) {
    bool ok = false;
    eachAttr(rec, size, [&](u32 type, const u8* a, u32 len) {
        if (type != 0x80 || !a[8] || a[9] || len < 0x40) return;
        u32 o = rd<u16>(a + 0x20);
        if (o < len) ok = decodeRuns(a + o, a + len, out);
    });
    return ok;
}

namespace {
constexpr u32 CHUNK = 4 << 20;

struct Volume {
    HANDLE h = INVALID_HANDLE_VALUE;
    u32 cluster = 0, record = 0;
    std::vector<Run> runs;      // of $MFT itself

    bool open(wchar_t drive) {
        wchar_t dev[] = L"\\\\.\\X:";
        dev[4] = drive;
        h = CreateFileW(dev, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr);
        return h != INVALID_HANDLE_VALUE;
    }
    bool readDisk(u64 off, u8* buf, u32 n) const {
        while (n) {
            OVERLAPPED o{};
            o.Offset = (DWORD)off;
            o.OffsetHigh = (DWORD)(off >> 32);
            DWORD got = 0;
            if (!ReadFile(h, buf, n, &got, &o) || !got) return false;
            off += got, buf += got, n -= got;
        }
        return true;
    }
    // Reads [off, off + n) of a stream described by runs. Both are cluster aligned.
    bool readRuns(const std::vector<Run>& rs, u64 off, u8* buf, u32 n) const {
        u64 pos = 0;
        for (const Run& r : rs) {
            u64 len = r.clusters * cluster;
            if (off < pos + len && n) {
                u64 in = off - pos;
                u32 k = (u32)(std::min<u64>)(len - in, n);
                if (r.lcn < 0) memset(buf, 0, k);
                else if (!readDisk(r.lcn * cluster + in, buf, k)) return false;
                buf += k, off += k, n -= k;
            }
            pos += len;
        }
        return n == 0;
    }
};

struct Aligned {
    u8* p;
    explicit Aligned(size_t n) : p((u8*)VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)) {}
    ~Aligned() { if (p) VirtualFree(p, 0, MEM_RELEASE); }
    Aligned(const Aligned&) = delete;
};

// Record 0 describes the MFT. A badly fragmented one continues in extension records.
bool loadMftRuns(Volume& v, u64 mftLcn) {
    const u32 step = (std::max)(v.cluster, v.record);
    Aligned b(step);
    if (!b.p || !v.readDisk(mftLcn * v.cluster, b.p, step)) return false;
    std::vector<u8> rec(b.p, b.p + v.record);
    if (!applyFixup(rec.data(), v.record) || !dataRuns(rec.data(), v.record, v.runs)) return false;

    std::vector<u8> list;
    bool ok = true;
    eachAttr(rec.data(), v.record, [&](u32 type, const u8* a, u32 len) {
        if (type != 0x20) return;
        u32 n;
        if (const u8* c = resident(a, len, n)) {
            list.assign(c, c + n);
        } else if (a[8] && len >= 0x40) {
            std::vector<Run> rs;
            u32 o = rd<u16>(a + 0x20);
            u64 bytes = rd<u64>(a + 0x30), full = (bytes + v.cluster - 1) / v.cluster * v.cluster;
            Aligned lb(full && full <= CHUNK ? (size_t)full : 1);
            if (o >= len || full > CHUNK || !lb.p || !decodeRuns(a + o, a + len, rs) || !v.readRuns(rs, 0, lb.p, (u32)full)) ok = false;
            else list.assign(lb.p, lb.p + bytes);
        }
    });
    if (!ok) return false;

    // Entries are ordered by starting VCN, so each extent is reachable through the previous ones.
    for (size_t o = 0; o + 0x1A <= list.size();) {
        const u8* e = list.data() + o;
        u32 len = rd<u16>(e + 4);
        if (len < 0x1A) break;
        u64 ref = rd<u64>(e + 0x10) & REF;
        if (rd<u32>(e) == 0x80 && !e[6] && ref != 0) {
            u64 at = ref * v.record, base = at / step * step;
            if (!v.readRuns(v.runs, base, b.p, step)) return false;
            rec.assign(b.p + (at - base), b.p + (at - base) + v.record);
            if (!applyFixup(rec.data(), v.record) || !dataRuns(rec.data(), v.record, v.runs)) return false;
        }
        o += len;
    }
    return true;
}

struct Name { u32 rec, parent, off; u16 len; };
struct Part {
    std::vector<Name> names;
    std::vector<wchar_t> text;
};

struct Job {
    Volume& v;
    wchar_t drive;
    Progress& p;
    u64 bytes;
    u32 records;
    std::vector<u64> alloc;
    std::vector<u8> flags;      // F_DIR | F_LINK, plus F_HIT as "in use"
    std::vector<Part> parts;
    std::atomic<u32> nextPart{0}, nextChunk{0};
    std::atomic<bool> failed{false};
};

void mftWorker(void* ctx) {
    Job& j = *(Job*)ctx;
    Part& part = j.parts[j.nextPart++];
    Aligned buf(CHUNK);
    // Reads on one synchronous handle are serialized, so every worker opens its own.
    Volume v = j.v;
    if (!buf.p || !v.open(j.drive)) {
        j.failed = true;
        return;
    }
    const u32 rs = j.v.record;
    Record r;
    while (!j.p.cancel && !j.failed) {
        u64 off = (u64)j.nextChunk++ * CHUNK;
        if (off >= j.bytes) break;
        u32 n = (u32)(std::min<u64>)(CHUNK, j.bytes - off);
        u32 padded = (n + v.cluster - 1) / v.cluster * v.cluster;
        if (!v.readRuns(v.runs, off, buf.p, padded)) {
            j.failed = true;
            break;
        }
        u64 files = 0;
        for (u32 o = 0; o + rs <= n; o += rs) {
            u8* rec = buf.p + o;
            u32 no = (u32)((off + o) / rs);
            if (!applyFixup(rec, rs) || !parseRecord(rec, rs, r)) continue;
            u64 owner = r.base ? r.base : no;
            if (owner >= j.records) continue;
            if (r.allocated && owner != BADCLUS_REC)
                InterlockedExchangeAdd64((LONG64*)&j.alloc[(u32)owner], (LONG64)r.allocated);
            if (!r.base) {
                j.flags[no] = F_HIT | (r.dir ? F_DIR : 0) | (r.link ? F_LINK : 0);
                files += !r.dir;
            }
            for (int k = 0; k < r.nameCount; k++) {
                const FileName& f = r.names[k];
                if (f.space == 2 || f.parent >= j.records) continue;   // 8.3 alias
                part.names.push_back({(u32)owner, (u32)f.parent, (u32)part.text.size(), f.len});
                part.text.insert(part.text.end(), f.text, f.text + f.len);
            }
        }
        j.p.files += files;
        j.p.done += n;
    }
    CloseHandle(v.h);
}
}

bool scanMft(wchar_t drive, Tree& t, Progress& p) {
    Volume v;
    if (!v.open(drive)) return false;

    NTFS_VOLUME_DATA_BUFFER nd{};
    DWORD got;
    bool ok = DeviceIoControl(v.h, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &nd, sizeof nd, &got, nullptr);
    if (ok) {
        v.cluster = nd.BytesPerCluster;
        v.record = nd.BytesPerFileRecordSegment;
        ok = v.cluster && v.record >= 1024 && v.record <= 65536 && !(v.record & (v.record - 1)) &&
             (u64)nd.MftValidDataLength.QuadPart / v.record < NONE && loadMftRuns(v, nd.MftStartLcn.QuadPart);
    }
    if (!ok) {
        CloseHandle(v.h);
        return false;
    }

    Job j{v, drive, p, (u64)nd.MftValidDataLength.QuadPart, (u32)(nd.MftValidDataLength.QuadPart / v.record)};
    j.alloc.resize(j.records);
    j.flags.resize(j.records);
    p.total = j.bytes;
    u32 threads = (std::min)(cpuCount(), 8u);
    j.parts.resize(threads);
    runThreads(threads, mftWorker, &j);
    CloseHandle(v.h);
    if (j.failed || p.cancel || j.records <= ROOT_REC) return false;

    size_t nn = 1, nt = 0;
    for (Part& q : j.parts) nn += q.names.size(), nt += q.text.size();
    std::vector<Raw> raw;
    raw.reserve(nn);
    t.names.clear();
    t.names.reserve(nt);
    std::vector<u32> rawOf(j.records, NONE);
    raw.push_back({});
    raw[0].flags = F_DIR;
    raw[0].size = j.alloc[ROOT_REC];
    rawOf[ROOT_REC] = 0;
    for (Part& q : j.parts) {
        u32 base = (u32)t.names.size();
        t.names.insert(t.names.end(), q.text.begin(), q.text.end());
        for (const Name& f : q.names) {
            if (f.rec == ROOT_REC || !j.flags[f.rec]) continue;
            Raw x;
            x.parent = f.parent;    // record number for now
            x.name = base + f.off;
            x.len = f.len;
            x.flags = j.flags[f.rec] & (F_DIR | F_LINK);
            if (f.rec < FIRST_USER_REC) x.flags |= F_META;
            if (!(x.flags & F_DIR)) x.kind = kindOf(t.names.data() + x.name, x.len);
            if (rawOf[f.rec] == NONE) {
                rawOf[f.rec] = (u32)raw.size();
                x.size = j.alloc[f.rec];
            } else {
                x.flags |= F_HARD;
            }
            raw.push_back(x);
        }
        q = {};
    }
    for (size_t i = 1; i < raw.size(); i++) raw[i].parent = rawOf[raw[i].parent];
    build(raw, t);
    t.mft = true;
    return true;
}
