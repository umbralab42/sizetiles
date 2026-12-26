#pragma once
#include <windows.h>
#include <atomic>
#include <string>
#include <vector>

using u8 = unsigned char;
using u16 = unsigned short;
using u32 = unsigned int;
using u64 = unsigned long long;

constexpr u32 NONE = 0xFFFFFFFF;

enum Kind : u8 { K_OTHER, K_VIDEO, K_IMAGE, K_AUDIO, K_ARCHIVE, K_DOC, K_CODE, K_PROGRAM, K_DATA, K_COUNT };

enum Flag : u8 {
    F_DIR = 1,
    F_LINK = 2,     // junction / symlink / mount point, never followed
    F_HARD = 4,     // extra name of a file already counted elsewhere
    F_DENIED = 8,   // folder could not be listed
    F_GONE = 16,    // recycled from inside the app
    F_META = 32,    // NTFS metadata file
    F_OPEN = 64,    // UI: expanded in the list
    F_HIT = 128,    // UI: matches the search, or lies inside a match
};

// What scanners produce: any order, linked by parent index. Item 0 is the root.
struct Raw {
    u64 size = 0;
    u64 id = 0;     // file id for hardlink detection; build() reuses it as a file counter
    u32 parent = NONE;
    u32 name = 0;
    u16 len = 0;
    u8 flags = 0;
    u8 kind = 0;
};

// Final tree: BFS order, children contiguous and sorted by size, largest first.
struct Node {
    u64 size;
    u32 parent, first, count, name, files;
    u16 len;
    u8 flags, kind;
};

struct Tree {
    std::vector<Node> nodes;
    std::vector<wchar_t> names;
    std::wstring root;      // "C:\" or "D:\some\folder"
    bool mft = false;
    u32 denied = 0;
    u64 volumeUsed = 0;     // 0 unless a whole volume was scanned
    double seconds = 0;

    std::wstring name(u32 i) const;
    std::wstring path(u32 i) const;
    bool inside(u32 i, u32 ancestor) const;
    void remove(u32 i);     // subtracts the item from all its ancestors
};

struct Progress {
    std::atomic<u64> files{0}, bytes{0}, done{0}, total{0};
    std::atomic<bool> cancel{false};
};

void build(std::vector<Raw>& raw, Tree& t);
void dropHardlinks(std::vector<Raw>& raw);
Kind kindOf(const wchar_t* name, size_t len);
// Number style; main() replaces it with the user's language and regional settings.
struct Format {
    wchar_t decimal = L'.', group = L',';
    const wchar_t* unit[6] = {L"B", L"KB", L"MB", L"GB", L"TB", L"PB"};
};
extern Format g_fmt;
std::wstring fmtSize(u64 bytes);
std::wstring fmtNumber(double v, int digits);
std::wstring fmtCount(u64 n);

// Network drives, UNC paths and local links that lead to them.
bool isNetworkPath(const std::wstring& path);

bool scanMft(wchar_t drive, Tree& t, Progress& p);
bool scanWalk(const std::wstring& root, Tree& t, Progress& p);
// Picks the fastest method that works. False when cancelled or the root is unreadable.
bool scan(const std::wstring& root, Tree& t, Progress& p);

// Runs fn(ctx) on n threads and waits for all of them.
void runThreads(u32 n, void (*fn)(void*), void* ctx);
u32 cpuCount();
