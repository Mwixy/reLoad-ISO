// reLoad ISO - boot an ISO from an 8 GB partition on your own drive.
// Copyright (C) 2026 reLoad ISO contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#include <windows.h>
#include <string>
#include <vector>
#include <functional>
#include <atomic>

namespace rl {

// ---- Hard limits. These are the whole point of the safety model. ----------
constexpr ULONGLONG kMiB          = 1024ULL * 1024ULL;
constexpr ULONGLONG kGiB          = 1024ULL * kMiB;
constexpr ULONGLONG kPartSize     = 8ULL * kGiB;      // the ONLY size we create/touch
constexpr ULONGLONG kTolerance    = 16ULL * kMiB;     // alignment slack accepted when verifying
constexpr ULONGLONG kMinFreeAfter = 5ULL * kGiB;      // C: must keep this much free after shrinking
constexpr ULONGLONG kFat32MaxFile = 4ULL * kGiB - 1;  // FAT32 per-file limit
constexpr const wchar_t* kLabel   = L"RELOADISO";
constexpr const wchar_t* kRegKey  = L"SOFTWARE\\reLoadISO";
constexpr const wchar_t* kAppName = L"reLoad ISO";
constexpr const wchar_t* kVersion = L"1.0.0";

// Progress / logging sink handed to every long-running operation.
struct Progress {
    std::function<void(const std::wstring&)> onLog;
    std::function<void(double, const std::wstring&)> onStatus;  // fraction 0..1, or <0 = indeterminate
    std::atomic<bool>* cancel = nullptr;

    void Log(const std::wstring& s) const { if (onLog) onLog(s); }
    void Status(double f, const std::wstring& s) const { if (onStatus) onStatus(f, s); }
    bool Cancelled() const { return cancel && cancel->load(); }
};

std::wstring Fmt(const wchar_t* fmt, ...);
std::wstring LastErr(DWORD e = GetLastError());
std::wstring HumanSize(ULONGLONG bytes);
std::wstring HumanCount(ULONGLONG n);
std::wstring SystemPath(const wchar_t* exe);   // %SystemRoot%\System32\<exe>
std::wstring Trim(const std::wstring& s);
std::wstring Lower(std::wstring s);
std::wstring Decode(const std::string& raw);    // console output -> UTF-16

// Runs a trusted system tool (absolute path only), captures stdout+stderr.
// Only the pipe handles are inherited by the child.
bool RunProcess(const std::wstring& exe, const std::wstring& args, std::wstring* out, DWORD* exitCode,
                const std::function<void(const std::string&)>& onChunk = nullptr,
                std::atomic<bool>* cancel = nullptr);

}  // namespace rl
