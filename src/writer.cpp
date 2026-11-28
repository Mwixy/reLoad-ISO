// SPDX-License-Identifier: GPL-3.0-or-later
#include "writer.h"
#include "iso.h"
#include "boot.h"
#include "storage.h"
#include <winioctl.h>
#include <mutex>

namespace rl {
namespace {

// ---- FormatEx (fmifs.dll), as used by Rufus ---------------------------------
typedef BOOLEAN(__stdcall* PFmifsCallback)(int command, DWORD subAction, PVOID info);
typedef VOID(__stdcall* PFormatEx)(PWCHAR root, int mediaType, PWCHAR fs, PWCHAR label, BOOL quick, ULONG cluster, PFmifsCallback cb);
constexpr int kFmifsHardDisk = 0x0C;

std::mutex g_fmtMx;
const Progress* g_fmtP = nullptr;
bool g_fmtDone = false, g_fmtOk = false;
std::wstring g_fmtErr;

BOOLEAN __stdcall FormatCb(int cmd, DWORD, PVOID info) {
    switch (cmd) {
        case 0x00: if (g_fmtP && info) g_fmtP->Status(*(PDWORD)info / 100.0, Fmt(L"Formatting FAT32... %lu%%", *(PDWORD)info)); break;
        case 0x0B: g_fmtDone = true; g_fmtOk = info && *(BOOLEAN*)info; break;
        case 0x03: g_fmtErr = L"incompatible file system"; break;
        case 0x06: g_fmtErr = L"access denied"; break;
        case 0x07: g_fmtErr = L"media is write protected"; break;
        case 0x08: g_fmtErr = L"volume is in use"; break;
        case 0x09: g_fmtErr = L"quick format not possible"; break;
        case 0x0C: g_fmtErr = L"bad label"; break;
        case 0x10: case 0x11: g_fmtErr = L"cluster size not supported"; break;
        case 0x12: case 0x13: g_fmtErr = L"volume size not supported"; break;
        case 0x01: case 0x0E: case 0x0F: break;  // structure progress / text output
        default: if (g_fmtErr.empty()) g_fmtErr = Fmt(L"FormatEx code 0x%02X", cmd); break;
    }
    return TRUE;
}

// ---- copy progress ---------------------------------------------------------
struct CopyCtx {
    const Progress* p;
    ULONGLONG base = 0, total = 0;
    DWORD lastTick = 0;
    ULONGLONG startTick = 0;
    const wchar_t* verb = L"Copying";
    std::wstring name;
};

std::wstring Eta(ULONGLONG secs) {
    if (secs > 99 * 60) return L"";
    return Fmt(L" - %llu:%02llu left", secs / 60, secs % 60);
}

void Report(CopyCtx& c, ULONGLONG cur, bool force) {
    DWORD now = GetTickCount();
    if (!force && now - c.lastTick < 90) return;
    c.lastTick = now;
    double el = (GetTickCount64() - c.startTick) / 1000.0;
    double speed = el > 0.5 ? cur / el : 0;
    std::wstring sp = speed > 0 ? Fmt(L" - %.0f MB/s", speed / kMiB) : L"";
    std::wstring eta = speed > 0 ? Eta((ULONGLONG)((c.total - cur) / speed)) : L"";
    c.p->Status(c.total ? (double)cur / c.total : 0,
                Fmt(L"%ls %ls / %ls%ls%ls", c.verb, HumanSize(cur).c_str(), HumanSize(c.total).c_str(), sp.c_str(), eta.c_str()));
}

std::wstring Src(const std::wstring& root, const std::wstring& rel) {
    std::wstring s = root + rel;
    if (s.size() >= 3 && s[1] == L':' && s.rfind(L"\\\\", 0) != 0) s = L"\\\\?\\" + s;
    return s;
}

// Builds a destination path and proves it stays inside the target volume.
bool Dst(const Record& r, const std::wstring& rel, std::wstring& out) {
    if (rel.empty() || rel[0] == L'\\' || rel.back() == L'\\' || rel.find(L':') != std::wstring::npos ||
        rel.find(L'/') != std::wstring::npos)
        return false;
    size_t a = 0;
    while (a <= rel.size()) {  // no "." / ".." / empty components
        size_t b = rel.find(L'\\', a);
        if (b == std::wstring::npos) b = rel.size();
        std::wstring comp = rel.substr(a, b - a);
        if (comp.empty() || comp == L"." || comp == L"..") return false;
        a = b + 1;
    }
    out = r.volPath + rel;
    return out.compare(0, r.volPath.size(), r.volPath) == 0;
}

bool FlushVolume(const Record& r) {
    HANDLE h = CreateFileW(StripSlash(r.volPath).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BOOL ok = FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
}


bool CompareFiles(const std::wstring& a, const std::wstring& b, ULONGLONG size, CopyCtx& c, std::wstring* err) {
    HANDLE ha = CreateFileW(a.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    HANDLE hb = CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr);
    if (ha == INVALID_HANDLE_VALUE || hb == INVALID_HANDLE_VALUE) {
        if (ha != INVALID_HANDLE_VALUE) CloseHandle(ha);
        if (hb != INVALID_HANDLE_VALUE) CloseHandle(hb);
        *err = L"Cannot open for verification: " + LastErr();
        return false;
    }
    const DWORD kBuf = 4 * 1024 * 1024;
    BYTE* ba = (BYTE*)VirtualAlloc(nullptr, kBuf, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    BYTE* bb = (BYTE*)VirtualAlloc(nullptr, kBuf, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    bool ok = ba && bb;
    ULONGLONG done = 0;
    while (ok && done < size) {
        if (c.p->Cancelled()) { *err = L"Cancelled."; ok = false; break; }
        DWORD na = 0, nb = 0;
        if (!ReadFile(ha, ba, kBuf, &na, nullptr) || !ReadFile(hb, bb, kBuf, &nb, nullptr)) { *err = L"Read error during verification: " + LastErr(); ok = false; break; }
        DWORD want = (DWORD)((size - done) < kBuf ? (size - done) : kBuf);
        if (na < want || nb < want || memcmp(ba, bb, want)) { *err = L"Verification mismatch"; ok = false; break; }
        done += want;
        Report(c, c.base + done, false);
    }
    if (ba) VirtualFree(ba, 0, MEM_RELEASE);
    if (bb) VirtualFree(bb, 0, MEM_RELEASE);
    CloseHandle(ha);
    CloseHandle(hb);
    return ok;
}

}  // namespace

static bool FormatViaFmifs(const Record& r, const Progress& p, std::wstring* err);

bool FormatTarget(const Record& r, const Progress& p, std::wstring* err) {
    p.Log(L"Formatting the reLoad partition as FAT32 (label RELOADISO)...");
    std::wstring e1, e2;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (StorageFormatFat32(r.volPath, p, &e1)) { p.Log(L"Format complete."); return true; }
        p.Log(L"Storage API format failed: " + e1);
        if (FormatViaFmifs(r, p, &e2)) return true;
        p.Log(L"FormatEx failed: " + e2);
        Sleep(2000);  // a freshly created volume can still be settling; try once more
    }
    *err = L"Format failed. Storage API: " + e1 + L" | FormatEx: " + e2;
    return false;
}

static bool FormatViaFmifs(const Record& r, const Progress& p, std::wstring* err) {
    HMODULE m = LoadLibraryExW(L"fmifs.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto fmt = m ? (PFormatEx)(void*)GetProcAddress(m, "FormatEx") : nullptr;
    if (!fmt) { *err = L"fmifs.dll FormatEx is unavailable."; return false; }

    // Dismount anything currently on the volume first.
    HANDLE h = CreateFileW(StripSlash(r.volPath).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD br;
        DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &br, nullptr);
        CloseHandle(h);
    }

    std::lock_guard<std::mutex> lk(g_fmtMx);
    g_fmtP = &p;
    g_fmtDone = g_fmtOk = false;
    g_fmtErr.clear();
    std::vector<wchar_t> root(r.volPath.begin(), r.volPath.end()), fs{L'F', L'A', L'T', L'3', L'2', 0},
        label(kLabel, kLabel + wcslen(kLabel));
    root.push_back(0);
    label.push_back(0);
    p.Status(0, L"Formatting FAT32...");
    fmt(root.data(), kFmifsHardDisk, fs.data(), label.data(), TRUE, 0, FormatCb);
    g_fmtP = nullptr;
    if (!g_fmtDone || !g_fmtOk) {
        *err = g_fmtErr.empty() ? (g_fmtDone ? L"reported failure without a reason" : L"never finished") : g_fmtErr;
        return false;
    }
    p.Log(L"Format complete.");
    return true;
}

// ---- Rufus engine glue -------------------------------------------------------
static const Progress* g_rlP = nullptr;

static void RlProgress(int op, double f) {
    const Progress* p = g_rlP;
    if (!p) return;
    if (p->Cancelled()) rl_cancel();
    const wchar_t* what = op == 7 ? L"Rufus: extracting image" : op == 8 ? L"Rufus: applying Windows customization"
                        : op == 9 ? L"Rufus: finalizing" : L"Rufus: working";
    if (f < 0) p->Status(-1, std::wstring(what) + L"...");
    else p->Status(f > 1 ? 1 : f, Fmt(L"%ls... %.0f%%", what, (f > 1 ? 1 : f) * 100));
}

struct RlScope {  // routes Rufus progress to `p` for the lifetime of the scope
    explicit RlScope(const Progress& p) { g_rlP = &p; }
    ~RlScope() { g_rlP = nullptr; }
};

bool InitRufusEngine(HINSTANCE inst, HWND logEdit) { return rl_init(inst, logEdit, RlProgress) != 0; }

static std::wstring Utf8ToW(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, 0);
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

bool RufusScan(const std::wstring& iso, RlImageInfo& info, const Progress& p, std::wstring* err) {
    RlScope scope(p);
    p.Status(-1, L"Rufus: analysing image...");
    if (!rl_scan(iso.c_str(), &info)) {
        if (p.Cancelled()) *err = L"Cancelled.";
        else if (info.dd_only) *err = L"Rufus can only write this image in DD (raw disk) mode, which cannot be done inside a partition.";
        else *err = L"Rufus could not read this image as a bootable ISO.";
        return false;
    }
    return true;
}

// Verifies the written files against the image. Files that Rufus deliberately changes
// (patched boot configs, split install.wim, Windows customization) are reported, not failed.
static bool VerifyAgainstIso(const Record& r, const std::wstring& iso, const Progress& p, std::wstring* err) {
    IsoMount m;
    if (!m.Mount(iso, err)) return false;
    IsoSummary s;
    if (!ScanTree(m.Root(), s, &p, err)) return false;
    CopyCtx v;
    v.p = &p;
    v.verb = L"Verifying";
    v.total = s.total;
    v.startTick = GetTickCount64();
    ULONGLONG same = 0, changed = 0;
    for (const auto& e : s.entries) {
        if (e.dir) continue;
        std::wstring dst;
        if (!Dst(r, e.rel, dst)) continue;
        std::wstring lr = Lower(e.rel);
        WIN32_FILE_ATTRIBUTE_DATA fa;
        bool exists = GetFileAttributesExW(dst.c_str(), GetFileExInfoStandard, &fa);
        ULONGLONG dsz = exists ? (((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) : 0;
        bool mayChange = lr.size() > 4 && (lr.substr(lr.size() - 4) == L".cfg" || lr.substr(lr.size() - 4) == L".txt" ||
                                           lr.substr(lr.size() - 5) == L".conf" || lr.substr(lr.size() - 4) == L".xml" ||
                                           lr == L"sources\\boot.wim" || lr == L"setup.exe" || lr == L"sources\\appraiserres.dll" ||
                                           lr.substr(lr.size() - 4) == L".wim" || lr.substr(lr.size() - 4) == L".esd");
        if (!exists || dsz != e.size) {
            if (mayChange || !exists) { ++changed; v.base += e.size; continue; }
            *err = L"Verification mismatch (size): " + e.rel;
            return false;
        }
        std::wstring cmpErr;
        if (!CompareFiles(Src(m.Root(), e.rel), dst, e.size, v, &cmpErr)) {
            if (cmpErr == L"Cancelled.") { *err = cmpErr; return false; }
            if (mayChange) { ++changed; v.base += e.size; continue; }
            *err = cmpErr + L": " + e.rel;
            return false;
        }
        ++same;
        v.base += e.size;
    }
    p.Log(Fmt(L"Verification passed: %llu files identical to the image, %llu intentionally changed by Rufus (patched/split/customized).",
              same, changed));
    return true;
}

bool RunWrite(const WriteJob& j, const Progress& p, std::wstring* err, std::wstring* warning) {
    Record r;
    std::wstring why;
    p.Status(-1, L"Running safety checks...");
    if (!VerifyTarget(false, r, &why)) { *err = L"Safety check failed - nothing was written. " + why; return false; }
    p.Log(Fmt(L"Safety check passed: Disk %lu, offset %llu, %ls, GPT %ls.", r.disk, r.offset, HumanSize(r.length).c_str(),
              GuidStr(r.partGuid).c_str()));
    if (FileIsOnVolume(j.iso, r.volPath)) { *err = L"The ISO is stored on the reLoad partition itself. Move it somewhere else first."; return false; }

    // ---- Rufus: analyse the image (fills Rufus' img_report used by the extraction) ----
    RlImageInfo info;
    if (!RufusScan(j.iso, info, p, err)) return false;
    p.Log(Fmt(L"Rufus: %ls, label \"%ls\", %ls.", Utf8ToW(info.kind).c_str(), Utf8ToW(info.label).c_str(),
              HumanSize(info.image_size).c_str()));
    if (!info.efi_x64) { *err = L"Rufus found no x64 UEFI boot loader in this image, so it cannot boot from a partition."; return false; }
    if (info.big_file_unsupported) { *err = L"The image has a file over 4 GB that Rufus cannot split for FAT32."; return false; }
    if (info.image_size + 64 * kMiB > r.length) { *err = Fmt(L"The image is %ls but the partition is 8 GB.", HumanSize(info.image_size).c_str()); return false; }

    if (p.Cancelled()) { *err = L"Cancelled."; return false; }
    if (!FormatTarget(r, p, err)) return false;
    if (!VerifyTarget(true, r, &why)) { *err = L"Safety check failed after format: " + why; return false; }

    // ---- Rufus: extract into the verified partition through a checked temporary letter ----
    {
        TempLetter tl;
        if (!tl.Mount(r.volPath, &why)) { *err = why; return false; }
        Record again;
        if (!VerifyTarget(true, again, &why)) { *err = L"Safety check failed before extraction: " + why; return false; }
        wchar_t letter = tl.Root()[0];
        p.Log(Fmt(L"Handing %lc: (the verified reLoad partition) to the Rufus engine...", letter));
        RlScope scope(p);
        if (!rl_extract(j.iso.c_str(), (char)letter)) {
            *err = p.Cancelled() || rl_cancelled() ? L"Cancelled." : L"Rufus failed to extract the image - see the log for details.";
            return false;
        }
        if (info.windows && j.wueFlags) {
            p.Log(L"Applying Rufus Windows customization...");
            if (!rl_customize((char)letter, j.wueFlags, j.wueUser.empty() ? nullptr : j.wueUser.c_str()))
                *warning = L"The image was written, but Rufus could not apply all Windows customization options. See the log.";
        }
    }
    p.Log(L"Rufus extraction complete.");

    p.Status(-1, L"Flushing to disk...");
    FlushVolume(r);

    if (j.verify && !VerifyAgainstIso(r, j.iso, p, err)) return false;

    if (j.bootNext) {
        std::wstring berr;
        Record cur;
        if (!VerifyTarget(true, cur, &why)) berr = why;
        else if (!CreateBootEntry(cur, p, &berr)) {}
        else p.Log(L"UEFI boot entry \"reLoad ISO\" set for the next restart (one time).");
        if (!berr.empty()) {
            *warning += std::wstring(warning->empty() ? L"" : L"\n\n") + L"The image was written, but the boot entry could not be set: " + berr +
                       L"\nYou can still pick \"reLoad ISO\" / the partition from your PC's boot menu (F12/F8/Esc at power-on).";
            p.Log(L"WARNING: " + berr);
        }
    }
    p.Status(1.0, L"Done - ready to boot.");
    return true;
}

}  // namespace rl
