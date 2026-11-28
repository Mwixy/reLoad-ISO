// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common.h"
#include "guard.h"
#include "rufus_bridge.h"

namespace rl {

struct WriteJob {
    std::wstring iso;
    bool verify = true;
    bool bootNext = true;
    int wueFlags = 0;           // Rufus Windows User Experience options (RL_WUE_*)
    std::string wueUser;        // UTF-8 local account name for RL_WUE_SET_USER
};

// Starts the Rufus engine: its log goes to `logEdit`, its progress to the current job.
bool InitRufusEngine(HINSTANCE inst, HWND logEdit);

// Rufus' image analysis (libcdio ISO/UDF scan, bootloader + Secure Boot checks).
bool RufusScan(const std::wstring& iso, RlImageInfo& info, const Progress& p, std::wstring* err);

// Quick-formats the (already verified) reLoad partition as FAT32 via fmifs FormatEx,
// the same native routine Rufus uses.
bool FormatTarget(const Record& r, const Progress& p, std::wstring* err);

// Full pipeline: verify target -> mount ISO -> format -> copy -> split WIM -> verify -> boot entry.
// On success `warning` may contain a non-fatal note.
bool RunWrite(const WriteJob& j, const Progress& p, std::wstring* err, std::wstring* warning);

}  // namespace rl
