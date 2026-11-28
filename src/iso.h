// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common.h"

namespace rl {

struct IsoEntry {
    std::wstring rel;   // path relative to the image root, '\' separated
    ULONGLONG size = 0;
    bool dir = false;
};

struct IsoSummary {
    std::wstring path, label, kind;
    ULONGLONG total = 0, files = 0, dirs = 0, isoSize = 0;
    bool efiX64 = false, efiAny = false, windows = false;
    std::wstring bigWimRel;       // sources\install.wim > 4 GB -> will be split
    ULONGLONG bigWimSize = 0;
    std::wstring oversize;        // any other file > 4 GB (cannot go on FAT32)
    std::vector<IsoEntry> entries;
};

// Read-only ISO attach through the native Virtual Disk API.
// Detaches automatically when destroyed (even if the app crashes).
class IsoMount {
public:
    ~IsoMount() { Unmount(); }
    bool Mount(const std::wstring& iso, std::wstring* err);
    void Unmount();
    const std::wstring& Root() const { return root_; }
private:
    HANDLE h_ = nullptr;
    std::wstring root_;
};

bool ScanTree(const std::wstring& root, IsoSummary& s, const Progress* p, std::wstring* err);
bool InspectIso(const std::wstring& iso, IsoSummary& s, const Progress& p, std::wstring* err);

}  // namespace rl
