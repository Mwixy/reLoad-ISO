// SPDX-License-Identifier: GPL-3.0-or-later
#include "guard.h"
#include <winioctl.h>
#include <objbase.h>

namespace rl {

// GPT "Microsoft basic data" partition type.
static const GUID kBasicData = {0xebd0a0a2, 0xb9e5, 0x4433, {0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7}};

std::wstring StripSlash(std::wstring p) {
    while (!p.empty() && p.back() == L'\\') p.pop_back();
    return p;
}

static std::wstring WithSlash(std::wstring p) {
    if (p.empty() || p.back() != L'\\') p += L'\\';
    return p;
}

bool SameVol(const std::wstring& a, const std::wstring& b) {
    return _wcsicmp(StripSlash(a).c_str(), StripSlash(b).c_str()) == 0;
}

std::wstring GuidStr(const GUID& g) {
    wchar_t buf[64];
    StringFromGUID2(g, buf, 64);
    return buf;
}

bool ParseGuid(const std::wstring& s, GUID& g) {
    if (s.size() != 38 || s.front() != L'{' || s.back() != L'}') return false;
    return SUCCEEDED(CLSIDFromString(s.c_str(), &g));
}

bool QueryVolumeId(const std::wstring& volPath, VolumeId& v, std::wstring* why) {
    auto fail = [&](const std::wstring& s) { if (why) *why = s; return false; };
    HANDLE h = CreateFileW(StripSlash(volPath).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail(L"Volume not found: " + LastErr());
    STORAGE_DEVICE_NUMBER sdn{};
    PARTITION_INFORMATION_EX pie{};
    VOLUME_DISK_EXTENTS ext{};
    DWORD br = 0;
    bool ok1 = DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &sdn, sizeof(sdn), &br, nullptr);
    bool ok2 = DeviceIoControl(h, IOCTL_DISK_GET_PARTITION_INFO_EX, nullptr, 0, &pie, sizeof(pie), &br, nullptr);
    bool ok3 = DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, &ext, sizeof(ext), &br, nullptr);
    DWORD e3 = GetLastError();
    CloseHandle(h);
    if (!ok1 || !ok2) return fail(L"Could not query volume location.");
    if (!ok3) return fail(e3 == ERROR_MORE_DATA ? L"Volume spans multiple extents (dynamic/spanned) - refused."
                                                : L"Could not query volume extents.");
    if (ext.NumberOfDiskExtents != 1 || ext.Extents[0].DiskNumber != sdn.DeviceNumber ||
        (ULONGLONG)ext.Extents[0].StartingOffset.QuadPart != (ULONGLONG)pie.StartingOffset.QuadPart)
        return fail(L"Volume layout is not a single simple partition - refused.");
    v.disk = sdn.DeviceNumber;
    v.partNo = sdn.PartitionNumber;
    v.offset = pie.StartingOffset.QuadPart;
    v.length = pie.PartitionLength.QuadPart;
    v.style = pie.PartitionStyle;
    if (pie.PartitionStyle == PARTITION_STYLE_GPT) {
        v.type = pie.Gpt.PartitionType;
        v.id = pie.Gpt.PartitionId;
    }
    return true;
}

bool WindowsVolume(std::wstring& volPath, VolumeId& v, std::wstring* why) {
    wchar_t win[MAX_PATH], vol[64];
    if (!GetWindowsDirectoryW(win, MAX_PATH)) { if (why) *why = L"No Windows directory?"; return false; }
    wchar_t root[4] = {win[0], L':', L'\\', 0};
    if (!GetVolumeNameForVolumeMountPointW(root, vol, 64)) { if (why) *why = L"Cannot resolve Windows volume."; return false; }
    volPath = vol;
    return QueryVolumeId(volPath, v, why);
}

bool FindVolumeAt(DWORD disk, ULONGLONG offset, std::wstring& volPath) {
    wchar_t name[64];
    HANDLE f = FindFirstVolumeW(name, 64);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        VolumeId v;
        if (QueryVolumeId(name, v, nullptr) && v.disk == disk && v.offset == offset) {
            volPath = WithSlash(name);
            found = true;
            break;
        }
    } while (FindNextVolumeW(f, name, 64));
    FindVolumeClose(f);
    return found;
}

// ---- registry record (HKLM: writable by administrators only) ---------------
bool SaveRecord(const Record& r) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kRegKey, 0, nullptr, 0, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &k, nullptr))
        return false;
    std::wstring g = GuidStr(r.partGuid), sg = GuidStr(r.srcGuid);
    bool ok = !RegSetValueExW(k, L"SourceGuid", 0, REG_SZ, (const BYTE*)sg.c_str(), DWORD((sg.size() + 1) * 2)) &&
              !RegSetValueExW(k, L"SourceOffset", 0, REG_QWORD, (const BYTE*)&r.srcOffset, sizeof(ULONGLONG)) &&
!RegSetValueExW(k, L"VolumePath", 0, REG_SZ, (const BYTE*)r.volPath.c_str(), DWORD((r.volPath.size() + 1) * 2)) &&
              !RegSetValueExW(k, L"PartitionGuid", 0, REG_SZ, (const BYTE*)g.c_str(), DWORD((g.size() + 1) * 2)) &&
              !RegSetValueExW(k, L"DiskNumber", 0, REG_DWORD, (const BYTE*)&r.disk, sizeof(DWORD)) &&
              !RegSetValueExW(k, L"Offset", 0, REG_QWORD, (const BYTE*)&r.offset, sizeof(ULONGLONG)) &&
              !RegSetValueExW(k, L"Length", 0, REG_QWORD, (const BYTE*)&r.length, sizeof(ULONGLONG)) &&
              !RegSetValueExW(k, L"BcdId", 0, REG_SZ, (const BYTE*)r.bcdId.c_str(), DWORD((r.bcdId.size() + 1) * 2));
    RegCloseKey(k);
    return ok;
}

bool SaveBcdId(const std::wstring& id) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kRegKey, 0, KEY_WRITE | KEY_WOW64_64KEY, &k)) return false;
    bool ok = !RegSetValueExW(k, L"BcdId", 0, REG_SZ, (const BYTE*)id.c_str(), DWORD((id.size() + 1) * 2));
    RegCloseKey(k);
    return ok;
}

static bool RegStr(HKEY k, const wchar_t* name, std::wstring& out) {
    wchar_t buf[512];
    DWORD sz = sizeof(buf);
    if (RegGetValueW(k, nullptr, name, RRF_RT_REG_SZ, nullptr, buf, &sz)) return false;
    out = buf;
    return true;
}

bool LoadRecord(Record& r) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kRegKey, 0, KEY_READ | KEY_WOW64_64KEY, &k)) return false;
    std::wstring g;
    DWORD sz = sizeof(DWORD);
    bool ok = RegStr(k, L"VolumePath", r.volPath) && RegStr(k, L"PartitionGuid", g) && ParseGuid(g, r.partGuid) &&
              !RegGetValueW(k, nullptr, L"DiskNumber", RRF_RT_REG_DWORD, nullptr, &r.disk, &sz);
    sz = sizeof(ULONGLONG);
    ok = ok && !RegGetValueW(k, nullptr, L"Offset", RRF_RT_REG_QWORD, nullptr, &r.offset, &sz);
    sz = sizeof(ULONGLONG);
    ok = ok && !RegGetValueW(k, nullptr, L"Length", RRF_RT_REG_QWORD, nullptr, &r.length, &sz);
    if (!RegStr(k, L"BcdId", r.bcdId)) r.bcdId.clear();
    std::wstring sg;
    sz = sizeof(ULONGLONG);
    if (RegGetValueW(k, nullptr, L"SourceOffset", RRF_RT_REG_QWORD, nullptr, &r.srcOffset, &sz)) r.srcOffset = 0;
    if (!RegStr(k, L"SourceGuid", sg) || !ParseGuid(sg, r.srcGuid)) r.srcGuid = GUID{};
    RegCloseKey(k);
    return ok;
}

void ClearRecord() {
    RegDeleteKeyExW(HKEY_LOCAL_MACHINE, kRegKey, KEY_WOW64_64KEY, 0);
}

// ---- the gatekeeper ---------------------------------------------------------
bool VerifyTarget(bool requireFs, Record& r, std::wstring* why) {
    auto fail = [&](const std::wstring& s) { if (why) *why = s; return false; };
    if (!LoadRecord(r)) return fail(L"No reLoad partition is registered on this PC.");
    if (r.volPath.rfind(L"\\\\?\\Volume{", 0) != 0 || r.volPath.size() != 49)
        return fail(L"Registered volume path is malformed.");

    std::wstring winVol;
    VolumeId win;
    if (!WindowsVolume(winVol, win, why)) return false;
    if (SameVol(winVol, r.volPath)) return fail(L"Registered volume is the Windows volume - refused.");

    VolumeId v;
    std::wstring w;
    if (!QueryVolumeId(r.volPath, v, &w)) return fail(L"reLoad partition not found (" + w + L").");
    if (v.style != PARTITION_STYLE_GPT) return fail(L"Target is not a GPT partition - refused.");
    if (!IsEqualGUID(v.type, kBasicData)) return fail(L"Target is not a basic data partition (EFI/MSR/Recovery?) - refused.");
    if (!IsEqualGUID(v.id, r.partGuid)) return fail(L"Partition GUID does not match the one reLoad ISO created - refused.");
    if (v.disk != r.disk) return fail(L"Target is not on the disk it was created on - refused.");
    if (v.offset != r.offset) return fail(L"Partition moved since it was created - refused.");
    if (v.length != r.length) return fail(L"Partition size changed since it was created - refused.");
    if (v.length + kTolerance < kPartSize || v.length > kPartSize + kTolerance)
        return fail(L"Target is not an 8 GB partition - refused.");
    if (v.disk == win.disk && v.offset < win.offset + win.length && win.offset < v.offset + v.length)
        return fail(L"Target overlaps the Windows partition - refused.");
    std::wstring srcVol;
    VolumeId src;
    if (r.srcOffset && FindVolumeAt(r.disk, r.srcOffset, srcVol) && QueryVolumeId(srcVol, src, nullptr)) {
        if (SameVol(srcVol, r.volPath)) return fail(L"Target is the source drive - refused.");
        if (v.offset < src.offset + src.length && src.offset < v.offset + v.length)
            return fail(L"Target overlaps the drive it was taken from - refused.");
    }

    if (requireFs) {
        wchar_t label[MAX_PATH + 1] = {}, fs[MAX_PATH + 1] = {};
        if (!GetVolumeInformationW(r.volPath.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, fs, MAX_PATH))
            return fail(L"Cannot read the reLoad file system: " + LastErr());
        if (_wcsicmp(label, kLabel) || _wcsicmp(fs, L"FAT32"))
            return fail(Fmt(L"Unexpected file system on target (%ls, label \"%ls\") - refused.", fs, label));
    }
    return true;
}

bool FileIsOnVolume(const std::wstring& path, const std::wstring& volPath) {
    wchar_t root[MAX_PATH], vol[64];
    if (!GetVolumePathNameW(path.c_str(), root, MAX_PATH)) return false;
    if (!GetVolumeNameForVolumeMountPointW(root, vol, 64)) return false;
    return SameVol(vol, volPath);
}

// ---- temporary drive letter ------------------------------------------------
TempLetter::~TempLetter() {
    if (ours_ && !root_.empty()) DeleteVolumeMountPointW(root_.c_str());
}

bool TempLetter::Mount(const std::wstring& volPath, std::wstring* why) {
    std::wstring vp = WithSlash(volPath);
    // Already has a letter? Use it.
    wchar_t names[1024];
    DWORD len = 0;
    if (GetVolumePathNamesForVolumeNameW(vp.c_str(), names, 1024, &len)) {
        for (wchar_t* p = names; *p; p += wcslen(p) + 1) {
            if (wcslen(p) == 3 && p[1] == L':') { root_ = p; ours_ = false; return true; }
        }
    }
    DWORD used = GetLogicalDrives();
    for (wchar_t c = L'Z'; c >= L'D'; --c) {
        if (used & (1u << (c - L'A'))) continue;
        std::wstring r = std::wstring(1, c) + L":\\";
        if (!SetVolumeMountPointW(r.c_str(), vp.c_str())) continue;
        root_ = r;
        ours_ = true;
        wchar_t check[64];
        if (!GetVolumeNameForVolumeMountPointW(r.c_str(), check, 64) || !SameVol(check, vp)) {
            if (why) *why = L"Temporary drive letter did not map to the reLoad partition - refused.";
            return false;
        }
        return true;
    }
    if (why) *why = L"No free drive letter available.";
    return false;
}

}  // namespace rl
