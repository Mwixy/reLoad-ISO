// SPDX-License-Identifier: GPL-3.0-or-later
#include "common.h"
#include <cstdarg>
#include <cwchar>
#include <cwctype>

namespace rl {

std::wstring Fmt(const wchar_t* fmt, ...) {
    wchar_t buf[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf(buf, 4095, fmt, ap);
    va_end(ap);
    if (n < 0) n = 4095;
    buf[n] = 0;
    return buf;
}

std::wstring LastErr(DWORD e) {
    wchar_t* msg = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                 FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, e, 0, (LPWSTR)&msg, 0, nullptr);
    std::wstring s = n ? Trim(msg) : L"Unknown error";
    if (msg) LocalFree(msg);
    return Fmt(L"%ls (0x%08lX)", s.c_str(), e);
}

std::wstring HumanSize(ULONGLONG b) {
    if (b >= kGiB) return Fmt(L"%.2f GB", b / (double)kGiB);
    if (b >= kMiB) return Fmt(L"%.1f MB", b / (double)kMiB);
    if (b >= 1024) return Fmt(L"%.0f KB", b / 1024.0);
    return Fmt(L"%llu B", b);
}

std::wstring HumanCount(ULONGLONG n) {
    std::wstring s = std::to_wstring(n), out;
    int c = 0;
    for (auto it = s.rbegin(); it != s.rend(); ++it) {
        if (c && c % 3 == 0) out.insert(out.begin(), L',');
        out.insert(out.begin(), *it);
        ++c;
    }
    return out;
}

std::wstring SystemPath(const wchar_t* exe) {
    wchar_t dir[MAX_PATH];
    UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (!n || n >= MAX_PATH) return L"";
    return std::wstring(dir) + L"\\" + exe;
}

std::wstring Trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

std::wstring Decode(const std::string& raw) {
    // DISM/bcdedit may emit UTF-16 or OEM codepage when redirected.
    size_t zeros = 0;
    for (char c : raw) if (c == 0) ++zeros;
    if (raw.size() >= 2 && zeros * 3 > raw.size()) {
        std::wstring w(raw.size() / 2, 0);
        memcpy(&w[0], raw.data(), w.size() * 2);
        return w;
    }
    if (raw.empty()) return L"";
    int n = MultiByteToWideChar(CP_OEMCP, 0, raw.data(), (int)raw.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_OEMCP, 0, raw.data(), (int)raw.size(), &w[0], n);
    return w;
}

bool RunProcess(const std::wstring& exe, const std::wstring& args, std::wstring* out, DWORD* exitCode,
                const std::function<void(const std::string&)>& onChunk, std::atomic<bool>* cancel) {
    if (exe.empty() || exe.find(L':') != 1) { SetLastError(ERROR_BAD_PATHNAME); return false; }
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    SIZE_T sz = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &sz);
    std::vector<BYTE> attrBuf(sz);
    auto attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)attrBuf.data();
    InitializeProcThreadAttributeList(attrs, 1, 0, &sz);
    HANDLE inherit[2] = {wr, nul};
    UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit,
                              (nul != INVALID_HANDLE_VALUE ? 2 : 1) * sizeof(HANDLE), nullptr, nullptr);

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdInput = nul;
    si.StartupInfo.hStdOutput = wr;
    si.StartupInfo.hStdError = wr;
    si.lpAttributeList = attrs;

    std::wstring cmd = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> cl(cmd.begin(), cmd.end());
    cl.push_back(0);
    wchar_t sysdir[MAX_PATH];
    GetSystemDirectoryW(sysdir, MAX_PATH);

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, sysdir,
                             &si.StartupInfo, &pi);
    DWORD e = GetLastError();
    DeleteProcThreadAttributeList(attrs);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { CloseHandle(rd); SetLastError(e); return false; }

    std::string all;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n) {
        std::string chunk(buf, n);
        all += chunk;
        if (onChunk) onChunk(chunk);
        if (cancel && cancel->load()) { TerminateProcess(pi.hProcess, ERROR_CANCELLED); break; }
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    if (out) *out = Decode(all);
    if (exitCode) *exitCode = code;
    return true;
}

}  // namespace rl
