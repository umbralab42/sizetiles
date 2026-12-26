#include "core.h"
#include <algorithm>

namespace {
struct Todo { std::wstring path; u32 id; };

struct Walk {
    Progress& p;
    SRWLOCK lock = SRWLOCK_INIT;
    CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
    std::vector<Todo> todo;
    u32 busy = 0;
    std::vector<Raw> raw;
    std::vector<wchar_t> names;
};

struct Batch {
    std::vector<Raw> items;
    std::vector<wchar_t> names;
    u64 files, bytes;

    void add(const wchar_t* s, u32 len, DWORD attr, DWORD tag, u64 size, u64 id) {
        if ((len == 1 && s[0] == L'.') || (len == 2 && s[0] == L'.' && s[1] == L'.')) return;
        Raw x;
        x.name = (u32)names.size();
        x.len = (u16)len;
        if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(tag)) x.flags |= F_LINK;
        if (attr & FILE_ATTRIBUTE_DIRECTORY) {
            x.flags |= F_DIR;
            // Listing such a folder would make a cloud provider download it.
            if (attr & FILE_ATTRIBUTE_RECALL_ON_OPEN) x.flags |= F_LINK;
        } else {
            x.size = size;
            x.id = id;
            x.kind = kindOf(s, len);
            files++;
            bytes += size;
        }
        names.insert(names.end(), s, s + len);
        items.push_back(x);
    }
};

// Portable but slower listing, for file systems without file id support.
bool listBasic(const std::wstring& dir, Batch& b) {
    WIN32_FIND_DATAW d;
    std::wstring mask = dir + (dir.back() == L'\\' ? L"*" : L"\\*");
    HANDLE h = FindFirstFileExW(mask.c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        u64 size = (u64)d.nFileSizeHigh << 32 | d.nFileSizeLow;
        b.add(d.cFileName, (u32)wcslen(d.cFileName), d.dwFileAttributes, d.dwReserved0, size, 0);
    } while (FindNextFileW(h, &d));
    FindClose(h);
    return true;
}

bool listDir(const std::wstring& dir, Batch& b, u8* buf, u32 cap) {
    HANDLE h = CreateFileW(dir.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool first = true, ok = true;
    for (;;) {
        if (!GetFileInformationByHandleEx(h, FileIdBothDirectoryInfo, buf, cap)) {
            DWORD e = GetLastError();
            if (e == ERROR_NO_MORE_FILES || (first && e == ERROR_FILE_NOT_FOUND)) break;
            ok = first && e != ERROR_ACCESS_DENIED && listBasic(dir, b);
            break;
        }
        first = false;
        for (u8* p = buf;;) {
            auto d = (FILE_ID_BOTH_DIR_INFO*)p;
            b.add(d->FileName, d->FileNameLength / 2, d->FileAttributes, d->EaSize, d->AllocationSize.QuadPart, d->FileId.QuadPart);
            if (!d->NextEntryOffset) break;
            p += d->NextEntryOffset;
        }
    }
    CloseHandle(h);
    return ok;
}

void walkWorker(void* ctx) {
    Walk& w = *(Walk*)ctx;
#ifndef _WIN64
    // Otherwise a 32-bit process sees SysWOW64 in place of the real System32.
    PVOID redirect;
    Wow64DisableWow64FsRedirection(&redirect);
#endif
    constexpr u32 CAP = 64 << 10;
    std::vector<u64> buf(CAP / 8);      // u64 keeps the records aligned
    Batch b;
    AcquireSRWLockExclusive(&w.lock);
    for (;;) {
        while (w.todo.empty() && w.busy && !w.p.cancel) SleepConditionVariableSRW(&w.cv, &w.lock, 100, 0);
        if (w.todo.empty() || w.p.cancel) break;
        Todo t = std::move(w.todo.back());
        w.todo.pop_back();
        w.busy++;
        ReleaseSRWLockExclusive(&w.lock);

        b.items.clear();
        b.names.clear();
        b.files = b.bytes = 0;
        bool ok = listDir(t.path, b, (u8*)buf.data(), CAP);
        w.p.files += b.files;
        w.p.bytes += b.bytes;

        AcquireSRWLockExclusive(&w.lock);
        if (!ok) w.raw[t.id].flags |= F_DENIED;
        u32 base = (u32)w.names.size();
        w.names.insert(w.names.end(), b.names.begin(), b.names.end());
        for (Raw& x : b.items) {
            if ((x.flags & (F_DIR | F_LINK)) == F_DIR) {
                std::wstring sub = t.path;
                if (sub.back() != L'\\') sub += L'\\';
                sub.append(b.names.data() + x.name, x.len);
                w.todo.push_back({std::move(sub), (u32)w.raw.size()});
            }
            x.name += base;
            x.parent = t.id;
            w.raw.push_back(x);
        }
        w.busy--;
        WakeAllConditionVariable(&w.cv);
    }
    ReleaseSRWLockExclusive(&w.lock);
    WakeAllConditionVariable(&w.cv);
}

// Lets an elevated process list folders its account has no explicit access to.
void enableBackupPrivilege() {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return;
    TOKEN_PRIVILEGES tp{1};
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(nullptr, L"SeBackupPrivilege", &tp.Privileges[0].Luid)) AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
    CloseHandle(tok);
}
}

bool scanWalk(const std::wstring& root, Tree& t, Progress& p) {
    enableBackupPrivilege();
    Walk w{p};
    w.raw.reserve(1 << 18);
    w.names.reserve(1 << 22);
    Raw r;
    r.flags = F_DIR;
    w.raw.push_back(r);
    std::wstring full = root.compare(0, 2, L"\\\\") == 0 ? L"\\\\?\\UNC\\" + root.substr(2) : L"\\\\?\\" + root;
    w.todo.push_back({full, 0});
    p.total = t.volumeUsed;
    runThreads((std::min)((std::max)(cpuCount(), 4u), 16u), walkWorker, &w);
    if (p.cancel || (w.raw.size() == 1 && (w.raw[0].flags & F_DENIED))) return false;

    wchar_t vol[MAX_PATH];
    DWORD fsFlags = 0;
    if (GetVolumePathNameW(root.c_str(), vol, MAX_PATH)) GetVolumeInformationW(vol, nullptr, 0, nullptr, nullptr, &fsFlags, nullptr, 0);
    if (fsFlags & FILE_SUPPORTS_HARD_LINKS) dropHardlinks(w.raw);
    t.names = std::move(w.names);
    build(w.raw, t);
    t.mft = false;
    return true;
}
