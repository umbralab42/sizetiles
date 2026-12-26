#pragma once
#include "core.h"

// Pure NTFS parsing helpers, separated from disk access so they can be tested.

struct Run { long long lcn; u64 clusters; };    // lcn < 0: sparse

struct FileName { u64 parent; const wchar_t* text; u8 len, space; };

struct Record {
    bool inUse, dir, link;
    u64 base;               // 0 for a base record, else the record this one extends
    u64 allocated;          // bytes held by all non-resident attributes starting here
    int nameCount;
    FileName names[48];
};

bool applyFixup(u8* rec, u32 size);
bool parseRecord(const u8* rec, u32 size, Record& out);
// Finds the unnamed $DATA extent in a record and appends its runs.
bool dataRuns(const u8* rec, u32 size, std::vector<Run>& out);
bool decodeRuns(const u8* p, const u8* end, std::vector<Run>& out);
