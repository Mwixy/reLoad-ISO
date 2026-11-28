// SPDX-License-Identifier: GPL-3.0-or-later
#include "boot.h"
#include <cwctype>

namespace rl {
namespace {

bool Bcd(const std::wstring& args, std::wstring& out, std::wstring* err) {
    DWORD code = 1;
    if (!RunProcess(SystemPath(L"bcdedit.exe"), args, &out, &code)) {
        if (err) *err = L"Could not run bcdedit: " + LastErr();
        return false;
    }
    if (code != 0) {
        if (err) *err = L"bcdedit " + args + L": " + Trim(out);
        return false;
    }
    return true;
}

bool ValidGuid(const std::wstring& s) {
    if (s.size() != 38 || s[0] != L'{' || s[37] != L'}') return false;
    for (int k = 1; k < 37; ++k) {
        bool dash = (k == 9 || k == 14 || k == 19 || k == 24);
        if (dash ? s[k] != L'-' : !iswxdigit(s[k])) return false;
    }
    return true;
}

bool ExtractGuid(const std::wstring& s, std::wstring& g) {
    for (size_t i = 0; i + 38 <= s.size(); ++i) {
        std::wstring c = s.substr(i, 38);
        if (ValidGuid(c)) { g = c; return true; }
    }
    return false;
}

std::wstring NtDevice(const std::wstring& volPath) {
    // \\?\Volume{GUID}\  ->  Volume{GUID}  ->  \Device\HarddiskVolumeN
    std::wstring name = StripSlash(volPath).substr(4);
    wchar_t buf[MAX_PATH] = {};
    if (!QueryDosDeviceW(name.c_str(), buf, MAX_PATH)) return L"";
    std::wstring d = buf;
    return d.rfind(L"\\Device\\", 0) == 0 ? d : L"";
}

}  // namespace

bool IsUefi() {
    GetFirmwareEnvironmentVariableW(L"", L"{00000000-0000-0000-0000-000000000000}", nullptr, 0);
    return GetLastError() != ERROR_INVALID_FUNCTION;
}

bool SecureBootOn() {
    DWORD v = 0, sz = sizeof(v);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State", L"UEFISecureBootEnabled",
                     RRF_RT_REG_DWORD, nullptr, &v, &sz))
        return false;
    return v == 1;
}

bool CreateBootEntry(const Record& r, const Progress& p, std::wstring* err) {
    std::wstring out, id;
    p.Status(-1, L"Adding the UEFI boot entry...");
    if (ValidGuid(r.bcdId) && Bcd(L"/enum " + r.bcdId, out, nullptr)) {
        id = r.bcdId;  // reuse the entry we made before
    } else {
        if (!Bcd(L"/copy {bootmgr} /d \"reLoad ISO\"", out, err)) return false;
        if (!ExtractGuid(out, id)) { *err = L"Unexpected bcdedit output."; return false; }
        SaveBcdId(id);
        std::wstring dev = NtDevice(r.volPath), e2;
        bool okDev = !dev.empty() && Bcd(L"/set " + id + L" device partition=" + dev, out, &e2);
        if (!okDev) {
            TempLetter tl;
            std::wstring why;
            if (tl.Mount(r.volPath, &why)) okDev = Bcd(L"/set " + id + L" device partition=" + tl.Drive(), out, &e2);
            else e2 = why;
        }
        if (!okDev || !Bcd(L"/set " + id + L" path \\EFI\\BOOT\\BOOTX64.EFI", out, &e2)) {
            Bcd(L"/delete " + id, out, nullptr);
            SaveBcdId(L"");
            *err = e2;
            return false;
        }
        Bcd(L"/set {fwbootmgr} displayorder " + id + L" /addlast", out, nullptr);
    }
    return Bcd(L"/set {fwbootmgr} bootsequence " + id, out, err);
}

bool RemoveBootEntry(const Record& r, const Progress& p, std::wstring* err) {
    if (!ValidGuid(r.bcdId)) return true;
    p.Status(-1, L"Removing the UEFI boot entry...");
    std::wstring out;
    bool ok = Bcd(L"/delete " + r.bcdId, out, err);
    SaveBcdId(L"");
    return ok;
}

bool RestartNow(std::wstring* err) {
    HANDLE tok;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid);
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
        CloseHandle(tok);
    }
    wchar_t msg[] = L"reLoad ISO: restarting into your ISO.";
    DWORD r = InitiateShutdownW(nullptr, msg, 5, SHUTDOWN_RESTART,
                                SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED);
    if (r) { *err = LastErr(r); return false; }
    return true;
}

}  // namespace rl
