// SPDX-License-Identifier: GPL-3.0-or-later
//
// guard: the single gatekeeper. Nothing in reLoad ISO formats, writes, or
// deletes anything unless VerifyTarget() has just confirmed that the target
// is *exactly* the 8 GB partition this app created and registered.
#pragma once
#include "common.h"

namespace rl {

// What the disk stack itself says about a volume (IOCTLs, not WMI, not names).
struct VolumeId {
    DWORD disk = 0, partNo = 0;
    ULONGLONG offset = 0, length = 0;
    int style = -1;          // PARTITION_STYLE_*
    GUID type{}, id{};       // GPT partition type / unique partition GUID
};

// What we recorded in HKLM when we created the partition.
struct Record {
    std::wstring volPath;    // \\?\Volume{...}\  (never a drive letter)
    DWORD disk = 0;
    ULONGLONG offset = 0, length = 0;
    GUID partGuid{};
    std::wstring bcdId;      // firmware boot entry we created, if any
    ULONGLONG srcOffset = 0; // partition the 8 GB was taken from (to give it back)
    GUID srcGuid{};
};

bool QueryVolumeId(const std::wstring& volPath, VolumeId& v, std::wstring* why);
bool WindowsVolume(std::wstring& volPath, VolumeId& v, std::wstring* why);
bool FindVolumeAt(DWORD disk, ULONGLONG offset, std::wstring& volPath);

bool LoadRecord(Record& r);
bool SaveRecord(const Record& r);
bool SaveBcdId(const std::wstring& id);
void ClearRecord();

// THE check. requireFs additionally demands label RELOADISO + FAT32.
bool VerifyTarget(bool requireFs, Record& r, std::wstring* why);

// Is the file at `path` stored on the volume `volPath`?
bool FileIsOnVolume(const std::wstring& path, const std::wstring& volPath);

std::wstring GuidStr(const GUID& g);
bool ParseGuid(const std::wstring& s, GUID& g);
bool SameVol(const std::wstring& a, const std::wstring& b);
std::wstring StripSlash(std::wstring p);

// Temporarily gives the verified volume a drive letter (needed by DISM/bcdedit),
// re-checks that the letter really maps to that volume, removes it on scope exit.
class TempLetter {
public:
    ~TempLetter();
    bool Mount(const std::wstring& volPath, std::wstring* why);
    const std::wstring& Root() const { return root_; }   // "Z:\"
    std::wstring Drive() const { return root_.substr(0, 2); }  // "Z:"
private:
    std::wstring root_;
    bool ours_ = false;
};

}  // namespace rl
