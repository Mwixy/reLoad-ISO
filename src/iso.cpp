// SPDX-License-Identifier: GPL-3.0-or-later
#include "iso.h"
#include "guard.h"
#include <winioctl.h>
#include <cwctype>

namespace rl {
namespace {

// Minimal Virtual Disk API declarations (loaded from System32 only).
struct RlStorageType { ULONG DeviceId; GUID VendorId; };
struct RlOpenParamsV1 { int Version; ULONG RWDepth; };
struct RlAttachParamsV1 { int Version; ULONG Reserved; };
typedef DWORD(WINAPI* POpen)(RlStorageType*, PCWSTR, DWORD, DWORD, void*, HANDLE*);
typedef DWORD(WINAPI* PAttach)(HANDLE, PSECURITY_DESCRIPTOR, DWORD, ULONG, void*, LPOVERLAPPED);
typedef DWORD(WINAPI* PPhys)(HANDLE, PULONG, PWSTR);
typedef DWORD(WINAPI* PDetach)(HANDLE, DWORD, ULONG);

constexpr ULONG kDeviceIso = 1;
constexpr DWORD kAccessRead = 0x000d0000;
constexpr DWORD kAttachReadOnly = 0x00000001;
const GUID kVendorMicrosoft = {0xEC984AEC, 0xA0F9, 0x47e9, {0x90, 0x1F, 0x71, 0x41, 0x5A, 0x66, 0x34, 0x5B}};

struct VdApi {
    POpen open = nullptr; PAttach attach = nullptr; PPhys phys = nullptr; PDetach detach = nullptr;
    VdApi() {
        HMODULE m = LoadLibraryExW(L"virtdisk.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return;
        open = (POpen)(void*)GetProcAddress(m, "OpenVirtualDisk");
        attach = (PAttach)(void*)GetProcAddress(m, "AttachVirtualDisk");
        phys = (PPhys)(void*)GetProcAddress(m, "GetVirtualDiskPhysicalPath");
        detach = (PDetach)(void*)GetProcAddress(m, "DetachVirtualDisk");
    }
    bool ok() const { return open && attach && phys && detach; }
};
VdApi& Vd() { static VdApi api; return api; }

bool SafeName(const std::wstring& n) {
    if (n.empty() || n == L"." || n == L"..") return false;
    for (wchar_t c : n)
        if (c < 32 || c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|')
            return false;
    return true;
}

}  // namespace

bool IsoMount::Mount(const std::wstring& iso, std::wstring* err) {
    Unmount();
    auto& vd = Vd();
    if (!vd.ok()) { *err = L"The Windows Virtual Disk service is unavailable."; return false; }
    RlStorageType st{kDeviceIso, kVendorMicrosoft};
    DWORD r = vd.open(&st, iso.c_str(), kAccessRead, 0, nullptr, &h_);
    if (r == ERROR_INVALID_PARAMETER) {
        RlOpenParamsV1 op{1, 0};
        r = vd.open(&st, iso.c_str(), kAccessRead, 0, &op, &h_);
    }
    if (r) { h_ = nullptr; *err = L"Cannot open the ISO: " + LastErr(r); return false; }
    RlAttachParamsV1 ap{1, 0};
    r = vd.attach(h_, nullptr, kAttachReadOnly, 0, &ap, nullptr);
    if (r) {
        *err = L"Cannot mount the ISO (if it is open in Explorer, eject it first): " + LastErr(r);
        CloseHandle(h_);
        h_ = nullptr;
        return false;
    }
    wchar_t phys[MAX_PATH] = {};
    ULONG sz = sizeof(phys);
    if ((r = vd.phys(h_, &sz, phys))) { *err = L"Cannot locate the mounted ISO: " + LastErr(r); Unmount(); return false; }
    const wchar_t* d = phys + wcslen(phys);
    while (d > phys && iswdigit(d[-1])) --d;
    DWORD num = wcstoul(d, nullptr, 10);

    // Find the CD-ROM volume belonging to this attach (by device number).
    for (int tries = 0; tries < 100 && root_.empty(); ++tries) {
        wchar_t name[64];
        HANDLE f = FindFirstVolumeW(name, 64);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                HANDLE h = CreateFileW(StripSlash(name).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (h == INVALID_HANDLE_VALUE) continue;
                STORAGE_DEVICE_NUMBER sdn{};
                DWORD br;
                bool ok = DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &sdn, sizeof(sdn), &br, nullptr);
                CloseHandle(h);
                if (!ok || sdn.DeviceType != FILE_DEVICE_CD_ROM || sdn.DeviceNumber != num) continue;
                if (!GetVolumeInformationW(name, nullptr, 0, nullptr, nullptr, nullptr, nullptr, 0)) continue;
                root_ = name;
                wchar_t names[512];
                DWORD len;
                if (GetVolumePathNamesForVolumeNameW(name, names, 512, &len) && wcslen(names) == 3) root_ = names;
                break;
            } while (FindNextVolumeW(f, name, 64));
            FindVolumeClose(f);
        }
        if (root_.empty()) Sleep(100);
    }
    if (root_.empty()) { *err = L"The mounted ISO did not show up as a volume."; Unmount(); return false; }
    return true;
}

void IsoMount::Unmount() {
    if (h_) {
        if (Vd().detach) Vd().detach(h_, 0, 0);
        CloseHandle(h_);
        h_ = nullptr;
    }
    root_.clear();
}

bool ScanTree(const std::wstring& root, IsoSummary& s, const Progress* p, std::wstring* err) {
    s.entries.clear();
    s.total = s.files = s.dirs = 0;
    s.efiX64 = s.efiAny = s.windows = false;
    s.bigWimRel.clear();
    s.oversize.clear();
    bool linux = false;
    wchar_t label[MAX_PATH + 1] = {};
    GetVolumeInformationW(root.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0);
    s.label = label;

    std::vector<std::wstring> stack{L""};
    while (!stack.empty()) {
        if (p && p->Cancelled()) { *err = L"Cancelled."; return false; }
        std::wstring rel = stack.back();
        stack.pop_back();
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileExW((root + rel + L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                    FIND_FIRST_EX_LARGE_FETCH);
        if (f == INVALID_HANDLE_VALUE) {
            if (rel.empty()) { *err = L"Cannot read the image: " + LastErr(); return false; }
            continue;
        }
        do {
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            if (!SafeName(name)) { FindClose(f); *err = L"Image contains an unsafe file name - refused."; return false; }
            std::wstring r = rel + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                s.entries.push_back({r, 0, true});
                s.dirs++;
                stack.push_back(r + L"\\");
            } else {
                ULONGLONG size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                s.entries.push_back({r, size, false});
                s.files++;
                s.total += size;
                std::wstring lr = Lower(r);
                if (lr == L"efi\\boot\\bootx64.efi") s.efiX64 = true;
                if (lr.rfind(L"efi\\boot\\boot", 0) == 0 && lr.size() > 4 && lr.substr(lr.size() - 4) == L".efi") s.efiAny = true;
                if (lr == L"sources\\install.wim" || lr == L"sources\\install.esd" || lr == L"sources\\boot.wim") s.windows = true;
                if (size > kFat32MaxFile) {
                    if (lr == L"sources\\install.wim") { s.bigWimRel = r; s.bigWimSize = size; }
                    else if (s.oversize.empty()) s.oversize = r;
                }
            }
            std::wstring lr = Lower(r);
            if (lr == L"casper" || lr == L"live" || lr == L"isolinux" || lr == L"boot\\grub" || lr == L"arch" || lr == L"images")
                linux = true;
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    s.kind = s.windows ? L"Windows setup" : linux ? L"Linux live / installer" : L"UEFI image";
    return true;
}

bool InspectIso(const std::wstring& iso, IsoSummary& s, const Progress& p, std::wstring* err) {
    s = IsoSummary{};
    s.path = iso;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(iso.c_str(), GetFileExInfoStandard, &fa) || (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        *err = L"That file cannot be read.";
        return false;
    }
    s.isoSize = ((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    p.Status(-1, L"Reading image...");
    IsoMount m;
    if (!m.Mount(iso, err)) return false;
    return ScanTree(m.Root(), s, &p, err);
}

}  // namespace rl
