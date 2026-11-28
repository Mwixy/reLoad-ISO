// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common.h"

namespace rl {

struct SystemInfo {
    bool uefi = false, secureBoot = false, gpt = false;
    DWORD disk = 0;
    ULONGLONG freeOnWindows = 0;
    wchar_t winLetter = L'C';
};
SystemInfo QuerySystem();

// A fixed drive the 8 GB can be taken from.
struct SourceDrive {
    wchar_t letter = 0;
    std::wstring volPath, label, fs;
    ULONGLONG freeBytes = 0, total = 0;
    DWORD disk = 0;
    ULONGLONG offset = 0;
    bool windows = false, eligible = false;
    std::wstring why;   // reason when not eligible
};
std::vector<SourceDrive> ListSourceDrives();

// Shrinks the chosen NTFS drive by exactly 8 GB, creates the 8 GB partition in
// the freed space, registers it, and formats it FAT32 "RELOADISO".
// If the shrink is blocked by the NTFS change journal, *usnBlocked is set.
bool CreateReloadPartition(const std::wstring& srcVol, const Progress& p, std::wstring* err, bool* usnBlocked = nullptr);

// Runs "fsutil usn deletejournal /d X:" (deletes change history only, never files).
bool DeleteUsnJournal(wchar_t letter, const Progress& p, std::wstring* err);

// Formats an already-verified volume FAT32/RELOADISO via MSFT_Volume.Format.
bool StorageFormatFat32(const std::wstring& volPath, const Progress& p, std::wstring* err);

// Deletes ONLY the registered, re-verified partition and gives the space back to C:.
bool RemoveReloadPartition(const Progress& p, std::wstring* err);

}  // namespace rl
