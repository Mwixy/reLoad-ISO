// SPDX-License-Identifier: GPL-3.0-or-later
//
// Partition management through the Windows Storage Management API
// (ROOT\Microsoft\Windows\Storage). Partitions are always addressed by
// (disk number, byte offset) and re-checked against the GPT GUID - never by
// drive letter or by a generated script.
#include "storage.h"
#include "guard.h"
#include "writer.h"
#include "boot.h"
#include <winioctl.h>
#include <wbemidl.h>
#include <oleauto.h>
#include <cwctype>

namespace rl {
namespace {

struct Bstr {
    BSTR b;
    explicit Bstr(const std::wstring& s) : b(SysAllocString(s.c_str())) {}
    ~Bstr() { SysFreeString(b); }
    operator BSTR() const { return b; }
};

template <class T> struct Com {
    T* p = nullptr;
    Com() = default;
    explicit Com(T* x) : p(x) {}
    Com(const Com&) = delete;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    operator T*() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

ULONGLONG VarU64(const VARIANT& v) {
    switch (v.vt) {
        case VT_BSTR: return v.bstrVal ? _wcstoui64(v.bstrVal, nullptr, 10) : 0;
        case VT_UI8: return v.ullVal;
        case VT_I8: return (ULONGLONG)v.llVal;
        case VT_UI4: return v.ulVal;
        case VT_I4: return (ULONGLONG)(ULONG)v.lVal;
        case VT_UI2: return v.uiVal;
        case VT_I2: return (ULONGLONG)(USHORT)v.iVal;
        case VT_UI1: return v.bVal;
        default: return 0;
    }
}

ULONGLONG GetU64(IWbemClassObject* o, const wchar_t* name) {
    VARIANT v;
    VariantInit(&v);
    ULONGLONG r = 0;
    if (SUCCEEDED(o->Get(name, 0, &v, nullptr, nullptr))) r = VarU64(v);
    VariantClear(&v);
    return r;
}

std::wstring GetStr(IWbemClassObject* o, const wchar_t* name) {
    VARIANT v;
    VariantInit(&v);
    std::wstring r;
    if (SUCCEEDED(o->Get(name, 0, &v, nullptr, nullptr)) && v.vt == VT_BSTR && v.bstrVal) r = v.bstrVal;
    VariantClear(&v);
    return r;
}

void PutU64(IWbemClassObject* o, const wchar_t* name, ULONGLONG val) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;  // WMI convention: uint64 travels as a decimal string
    v.bstrVal = SysAllocString(std::to_wstring(val).c_str());
    o->Put(name, 0, &v, 0);
    VariantClear(&v);
}

void PutBool(IWbemClassObject* o, const wchar_t* name, bool val) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = val ? VARIANT_TRUE : VARIANT_FALSE;
    o->Put(name, 0, &v, 0);
}

void PutStr(IWbemClassObject* o, const wchar_t* name, const wchar_t* val) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(val);
    o->Put(name, 0, &v, 0);
    VariantClear(&v);
}

std::wstring ExtMessage(IWbemClassObject* out) {
    VARIANT v;
    VariantInit(&v);
    std::wstring msg;
    if (SUCCEEDED(out->Get(L"ExtendedStatus", 0, &v, nullptr, nullptr))) {
        if (v.vt == VT_UNKNOWN && v.punkVal) {
            IWbemClassObject* st = nullptr;
            if (SUCCEEDED(v.punkVal->QueryInterface(IID_IWbemClassObject, (void**)&st))) {
                msg = GetStr(st, L"Message");
                st->Release();
            }
        }
    }
    VariantClear(&v);
    return Trim(msg);
}

class Wmi {
public:
    IWbemServices* svc = nullptr;
    ~Wmi() { if (svc) svc->Release(); }

    bool Connect(std::wstring* err) {
        IWbemLocator* loc = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, (void**)&loc);
        if (FAILED(hr)) { *err = Fmt(L"WMI unavailable (0x%08lX).", hr); return false; }
        Com<IWbemLocator> l(loc);
        hr = l->ConnectServer(Bstr(L"ROOT\\Microsoft\\Windows\\Storage"), nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
        if (FAILED(hr)) { *err = Fmt(L"Cannot open the Storage API (0x%08lX).", hr); return false; }
        CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                          RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
        return true;
    }

    IWbemClassObject* First(const std::wstring& wql) {
        IEnumWbemClassObject* en = nullptr;
        if (FAILED(svc->ExecQuery(Bstr(L"WQL"), Bstr(wql), WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en)))
            return nullptr;
        Com<IEnumWbemClassObject> e(en);
        IWbemClassObject* o = nullptr;
        ULONG n = 0;
        if (e->Next(WBEM_INFINITE, 1, &o, &n) != S_OK || !n) return nullptr;
        return o;
    }

    IWbemClassObject* Partition(DWORD disk, ULONGLONG offset) {
        return First(Fmt(L"SELECT * FROM MSFT_Partition WHERE DiskNumber=%lu AND Offset=%llu", disk, offset));
    }

    bool Exec(IWbemClassObject* inst, const wchar_t* cls, const wchar_t* method,
              const std::function<void(IWbemClassObject*)>& fill, IWbemClassObject** outp, std::wstring* err) {
        std::wstring path = GetStr(inst, L"__PATH");
        IWbemClassObject* c = nullptr;
        if (FAILED(svc->GetObject(Bstr(cls), 0, nullptr, &c, nullptr))) { *err = L"Storage class missing."; return false; }
        Com<IWbemClassObject> clsObj(c);
        IWbemClassObject* inDef = nullptr;
        clsObj->GetMethod(method, 0, &inDef, nullptr);
        Com<IWbemClassObject> def(inDef);
        IWbemClassObject* inInst = nullptr;
        if (def) def->SpawnInstance(0, &inInst);
        Com<IWbemClassObject> in(inInst);
        if (in && fill) fill(in);
        IWbemClassObject* out = nullptr;
        HRESULT hr = svc->ExecMethod(Bstr(path), Bstr(method), 0, nullptr, in, &out, nullptr);
        if (FAILED(hr) || !out) { *err = Fmt(L"%ls failed (0x%08lX).", method, hr); return false; }
        ULONG code = (ULONG)GetU64(out, L"ReturnValue");
        if (code != 0) {
            std::wstring m = ExtMessage(out);
            *err = Fmt(L"%ls failed with code %lu%ls%ls", method, code, m.empty() ? L"." : L": ", m.c_str());
            out->Release();
            return false;
        }
        if (outp) *outp = out; else out->Release();
        return true;
    }
};

bool SupportedSize(Wmi& w, IWbemClassObject* part, ULONGLONG& mn, ULONGLONG& mx, std::wstring* err) {
    IWbemClassObject* o = nullptr;
    if (!w.Exec(part, L"MSFT_Partition", L"GetSupportedSize", nullptr, &o, err)) return false;
    mn = GetU64(o, L"SizeMin");
    mx = GetU64(o, L"SizeMax");
    o->Release();
    return true;
}

bool Resize(Wmi& w, IWbemClassObject* part, ULONGLONG size, std::wstring* err) {
    return w.Exec(part, L"MSFT_Partition", L"Resize", [&](IWbemClassObject* in) { PutU64(in, L"Size", size); }, nullptr, err);
}

std::wstring WinRoot() {
    wchar_t win[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    return std::wstring(1, win[0]) + L":\\";
}

}  // namespace

SystemInfo QuerySystem() {
    SystemInfo s;
    s.uefi = IsUefi();
    s.secureBoot = SecureBootOn();
    std::wstring wv;
    VolumeId v;
    if (WindowsVolume(wv, v, nullptr)) {
        s.gpt = v.style == PARTITION_STYLE_GPT;
        s.disk = v.disk;
    }
    std::wstring root = WinRoot();
    s.winLetter = root[0];
    ULARGE_INTEGER fr{};
    if (GetDiskFreeSpaceExW(root.c_str(), &fr, nullptr, nullptr)) s.freeOnWindows = fr.QuadPart;
    return s;
}

static bool CheckSource(const std::wstring& vol, SourceDrive& d) {
    auto no = [&](const wchar_t* w) { d.why = w; d.eligible = false; return false; };
    d.volPath = vol;
    if (GetDriveTypeW(vol.c_str()) != DRIVE_FIXED) return no(L"not a fixed drive");
    wchar_t label[MAX_PATH + 1] = {}, fs[MAX_PATH + 1] = {};
    if (!GetVolumeInformationW(vol.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, fs, MAX_PATH)) return no(L"unreadable");
    d.label = label;
    d.fs = fs;
    ULARGE_INTEGER fr{}, tot{};
    if (GetDiskFreeSpaceExW(vol.c_str(), &fr, &tot, nullptr)) { d.freeBytes = fr.QuadPart; d.total = tot.QuadPart; }
    std::wstring winVol;
    VolumeId win, v;
    d.windows = WindowsVolume(winVol, win, nullptr) && SameVol(winVol, vol);
    if (!_wcsicmp(label, kLabel)) return no(L"this is the reLoad partition");
    if (_wcsicmp(fs, L"NTFS")) return no(L"not NTFS");
    if (!QueryVolumeId(vol, v, nullptr)) return no(L"not a simple partition");
    d.disk = v.disk;
    d.offset = v.offset;
    static const GUID basic = {0xebd0a0a2, 0xb9e5, 0x4433, {0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7}};
    if (v.style != PARTITION_STYLE_GPT) return no(L"disk is not GPT");
    if (!IsEqualGUID(v.type, basic)) return no(L"not a data partition");
    if (d.freeBytes < kPartSize + kMinFreeAfter) return no(L"needs 13 GB free");
    d.why.clear();
    d.eligible = true;
    return true;
}

std::vector<SourceDrive> ListSourceDrives() {
    std::vector<SourceDrive> out;
    DWORD mask = GetLogicalDrives();
    for (wchar_t c = L'A'; c <= L'Z'; ++c) {
        if (!(mask & (1u << (c - L'A')))) continue;
        wchar_t root[4] = {c, L':', L'\\', 0}, vol[64];
        if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
        if (!GetVolumeNameForVolumeMountPointW(root, vol, 64)) continue;
        SourceDrive d;
        d.letter = c;
        CheckSource(vol, d);
        out.push_back(d);
    }
    return out;
}

bool StorageFormatFat32(const std::wstring& volPath, const Progress& p, std::wstring* err) {
    Wmi w;
    if (!w.Connect(err)) return false;
    // Find the MSFT_Volume whose Path is exactly our verified volume GUID path.
    IEnumWbemClassObject* en = nullptr;
    if (FAILED(w.svc->CreateInstanceEnum(Bstr(L"MSFT_Volume"), WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en))) {
        *err = L"Cannot list volumes in the Storage API.";
        return false;
    }
    Com<IEnumWbemClassObject> e(en);
    IWbemClassObject* vol = nullptr;
    for (;;) {
        IWbemClassObject* o = nullptr;
        ULONG n = 0;
        if (e->Next(WBEM_INFINITE, 1, &o, &n) != S_OK || !n) break;
        if (SameVol(GetStr(o, L"Path"), volPath)) { vol = o; break; }
        o->Release();
    }
    if (!vol) { *err = L"The reLoad volume was not found in the Storage API."; return false; }
    Com<IWbemClassObject> v(vol);
    p.Status(-1, L"Formatting FAT32...");
    IWbemClassObject* out = nullptr;
    bool ok = w.Exec(v, L"MSFT_Volume", L"Format", [&](IWbemClassObject* in) {
        PutStr(in, L"FileSystem", L"FAT32");
        PutStr(in, L"FileSystemLabel", kLabel);
        PutBool(in, L"Full", false);
        PutBool(in, L"Force", true);
    }, &out, err);
    if (out) out->Release();
    return ok;
}

// Reads the newest Defrag Event 259 ("last unmovable file") for this volume from the
// last 10 minutes and reports whether it names the NTFS change journal.
static bool UsnJournalBlocks(const std::wstring& volPath) {
    std::wstring out;
    DWORD code = 1;
    if (!RunProcess(SystemPath(L"wevtutil.exe"),
                    L"qe Application \"/q:*[System[Provider[@Name='Microsoft-Windows-Defrag'] and (EventID=259) and "
                    L"TimeCreated[timediff(@SystemTime) <= 600000]]]\" /c:1 /rd:true /f:text",
                    &out, &code) || code != 0)
        return false;
    std::wstring o = Lower(out), guid = Lower(StripSlash(volPath).substr(4));  // "volume{...}"
    return o.find(guid) != std::wstring::npos && o.find(L"$usnjrnl") != std::wstring::npos;
}

bool DeleteUsnJournal(wchar_t letter, const Progress& p, std::wstring* err) {
    letter = (wchar_t)towupper(letter);
    if (letter < L'A' || letter > L'Z') { *err = L"Invalid drive."; return false; }
    p.Status(-1, Fmt(L"Deleting the NTFS change journal on %lc:...", letter));
    p.Log(Fmt(L"Running: fsutil usn deletejournal /d %lc:", letter));
    std::wstring out;
    DWORD code = 1;
    if (!RunProcess(SystemPath(L"fsutil.exe"), Fmt(L"usn deletejournal /d %lc:", letter), &out, &code)) {
        *err = L"Could not run fsutil: " + LastErr();
        return false;
    }
    if (code != 0) { *err = L"fsutil failed: " + Trim(out); return false; }
    p.Log(L"Change journal deleted. Windows will create a new one when needed.");
    return true;
}

bool CreateReloadPartition(const std::wstring& srcVolIn, const Progress& p, std::wstring* err, bool* usnBlocked) {
    if (usnBlocked) *usnBlocked = false;
    Record existing;
    if (LoadRecord(existing)) { *err = L"A reLoad partition is already registered."; return false; }
    if (!IsUefi()) { *err = L"This PC boots in legacy BIOS mode. reLoad ISO needs UEFI."; return false; }

    // Re-validate the chosen source drive from scratch (never trust the UI's copy).
    std::wstring why, winVol = srcVolIn;
    SourceDrive sd;
    if (!CheckSource(winVol, sd)) { *err = L"That drive cannot be used: " + sd.why + L"."; return false; }
    VolumeId win;
    if (!QueryVolumeId(winVol, win, err)) return false;
    wchar_t names[512];
    DWORD nlen = 0;
    std::wstring root = L"?:\\";
    if (GetVolumePathNamesForVolumeNameW(winVol.c_str(), names, 512, &nlen) && wcslen(names) == 3) root = names;

    Wmi w;
    if (!w.Connect(err)) return false;
    p.Status(-1, Fmt(L"Inspecting %lc:...", root[0]));
    Com<IWbemClassObject> part(w.Partition(win.disk, win.offset));
    if (!part) { *err = L"Could not find that partition in the Storage API."; return false; }
    ULONGLONG size = GetU64(part, L"Size"), sizeMin = 0, sizeMax = 0;
    if (size != win.length) { *err = L"Storage API and disk driver disagree about the partition - refused."; return false; }
    if (!SupportedSize(w, part, sizeMin, sizeMax, err)) return false;
    ULONGLONG newSize = size - kPartSize;
    if (newSize < sizeMin) {
        Sleep(1500);  // let the shrink analysis event land in the log
        if (usnBlocked && UsnJournalBlocks(winVol)) {
            *usnBlocked = true;
            *err = Fmt(L"%lc: can only be shrunk by %ls: the NTFS change journal ($UsnJrnl) is in the way.", root[0],
                       HumanSize(size - sizeMin).c_str());
            return false;
        }
        *err = Fmt(L"Windows can only shrink %lc: by %ls right now, because an unmovable system file sits near the end of the drive. "
                   L"Event Viewer > Windows Logs > Application, Event ID 259 (Defrag) names the file.%ls",
                   root[0], HumanSize(size - sizeMin).c_str(),
                   sd.windows ? L" On the Windows drive this is usually the page file or hibernation file (try powercfg /h off and restart)."
                              : L" If it is $UsnJrnl, run \"fsutil usn deletejournal /d X:\" as administrator and try again.");
        return false;
    }

    p.Log(Fmt(L"Shrinking %lc: from %ls to %ls (exactly 8 GB).", root[0], HumanSize(size).c_str(), HumanSize(newSize).c_str()));
    p.Status(-1, Fmt(L"Shrinking %lc: by 8 GB - this can take a few minutes...", root[0]));
    if (!Resize(w, part, newSize, err)) return false;

    VolumeId win2;
    if (!QueryVolumeId(winVol, win2, err)) return false;
    ULONGLONG newOffset = (win2.offset + win2.length + kMiB - 1) & ~(kMiB - 1);
    p.Log(Fmt(L"%lc: is now %ls. Creating the reLoad partition at offset %llu.", root[0], HumanSize(win2.length).c_str(), newOffset));

    Com<IWbemClassObject> disk(w.First(Fmt(L"SELECT * FROM MSFT_Disk WHERE Number=%lu", win.disk)));
    std::wstring cerr;
    bool created = false;
    if (disk) {
        p.Status(-1, L"Creating the 8 GB partition...");
        IWbemClassObject* out = nullptr;
        created = w.Exec(disk, L"MSFT_Disk", L"CreatePartition", [&](IWbemClassObject* in) {
            PutU64(in, L"Size", kPartSize);
            PutU64(in, L"Offset", newOffset);
            PutBool(in, L"AssignDriveLetter", false);
            PutStr(in, L"GptType", L"{ebd0a0a2-b9e5-4433-87c0-68b6b72699c7}");
        }, &out, &cerr);
        if (out) out->Release();
    } else {
        cerr = L"Disk not found in the Storage API.";
    }
    if (!created) {
        p.Log(Fmt(L"Partition creation failed, giving the space back to %lc: ", root[0]) + cerr);
        Com<IWbemClassObject> again(w.Partition(win.disk, win.offset));
        std::wstring rerr;
        if (!again || !Resize(w, again, size, &rerr))
            p.Log(Fmt(L"WARNING: could not extend %lc: back automatically. Use Disk Management > Extend Volume. ", root[0]) + rerr);
        *err = cerr;
        return false;
    }

    // Find the new volume through the disk stack (not by name) and register it.
    p.Status(-1, L"Waiting for the new volume...");
    std::wstring vol;
    for (int i = 0; i < 150 && !FindVolumeAt(win.disk, newOffset, vol); ++i) Sleep(200);
    if (vol.empty()) { *err = L"The new partition did not appear as a volume."; return false; }
    VolumeId nv;
    if (!QueryVolumeId(vol, nv, err)) return false;
    if (nv.length + kTolerance < kPartSize || nv.length > kPartSize + kTolerance) {
        *err = L"New partition has an unexpected size - stopping.";
        return false;
    }
    Record r;
    r.volPath = vol;
    r.disk = nv.disk;
    r.offset = nv.offset;
    r.length = nv.length;
    r.partGuid = nv.id;
    r.srcOffset = win.offset;
    r.srcGuid = win.id;
    if (!SaveRecord(r)) { *err = L"Could not save the partition record to the registry."; return false; }
    p.Log(L"Registered partition " + GuidStr(nv.id) + L" (" + vol + L").");

    Record vr;
    if (!VerifyTarget(false, vr, &why)) { *err = L"Safety check failed after creation: " + why; return false; }
    if (!FormatTarget(vr, p, err)) return false;
    if (!VerifyTarget(true, vr, &why)) { *err = L"Safety check failed after format: " + why; return false; }
    p.Log(L"The reLoad partition is ready.");
    return true;
}

bool RemoveReloadPartition(const Progress& p, std::wstring* err) {
    Record r;
    std::wstring why;
    p.Status(-1, L"Running safety checks...");
    if (!VerifyTarget(false, r, &why)) { *err = L"Safety check failed - nothing was changed. " + why; return false; }

    std::wstring berr;
    if (!r.bcdId.empty() && !RemoveBootEntry(r, p, &berr)) p.Log(L"Note: " + berr);

    // Dismount so nothing holds the volume open.
    HANDLE h = CreateFileW(StripSlash(r.volPath).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD br;
        DeviceIoControl(h, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &br, nullptr);
        DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &br, nullptr);
        CloseHandle(h);
    }

    Wmi w;
    if (!w.Connect(err)) return false;
    Com<IWbemClassObject> part(w.Partition(r.disk, r.offset));
    if (!part) { *err = L"Partition not found in the Storage API - nothing was changed."; return false; }
    GUID g{};
    ULONGLONG sz = GetU64(part, L"Size");
    if (!ParseGuid(GetStr(part, L"Guid"), g) || !IsEqualGUID(g, r.partGuid) || sz != r.length) {
        *err = L"Storage API returned a different partition than the registered one - nothing was changed.";
        return false;
    }
    p.Status(-1, L"Deleting the reLoad partition...");
    if (!w.Exec(part, L"MSFT_Partition", L"DeleteObject", nullptr, nullptr, err)) return false;
    ClearRecord();
    p.Log(L"reLoad partition deleted.");

    // Give the space back to the drive it came from (matched by disk + offset + GPT GUID).
    std::wstring winVol;
    VolumeId win;
    bool haveSrc = false;
    if (r.srcOffset && FindVolumeAt(r.disk, r.srcOffset, winVol) && QueryVolumeId(winVol, win, nullptr))
        haveSrc = IsEqualGUID(win.id, r.srcGuid);
    if (!haveSrc && !r.srcOffset) haveSrc = WindowsVolume(winVol, win, &why);  // older record
    if (!haveSrc) { p.Log(L"Could not locate the source drive to extend it. Use Disk Management > Extend Volume."); return true; }
    Com<IWbemClassObject> wp(w.Partition(win.disk, win.offset));
    ULONGLONG mn = 0, mx = 0;
    std::wstring e2;
    if (wp && SupportedSize(w, wp, mn, mx, &e2) && mx > win.length + kMiB) {
        p.Status(-1, L"Giving the space back...");
        if (Resize(w, wp, mx, &e2)) p.Log(Fmt(L"Source drive extended by %ls.", HumanSize(mx - win.length).c_str()));
        else p.Log(L"Could not extend the source drive automatically (" + e2 + L"). Use Disk Management > Extend Volume.");
    } else {
        p.Log(L"The freed 8 GB is not directly after the source drive (another partition was created in between, e.g. by an OS installer), so it was left as unallocated space. Nothing else was touched. You can use it from Disk Management or the installed OS.");
    }
    return true;
}

}  // namespace rl
