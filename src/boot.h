// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common.h"
#include "guard.h"

namespace rl {

bool IsUefi();
bool SecureBootOn();

// Adds a "reLoad ISO" UEFI firmware boot entry pointing at
// <reLoad partition>\EFI\BOOT\BOOTX64.EFI and sets it as the one-time
// BootNext. Windows stays the default boot option.
bool CreateBootEntry(const Record& r, const Progress& p, std::wstring* err);
bool RemoveBootEntry(const Record& r, const Progress& p, std::wstring* err);

bool RestartNow(std::wstring* err);

}  // namespace rl
