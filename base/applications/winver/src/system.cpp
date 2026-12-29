// SPDX-License-Identifier: GPL-3.0-or-later
#include "system.hpp"
#include <vector>
#include <cwctype>
#include <utility>
#include <winver.h>
#ifdef OROSI_IN_TREE
#include <buildno.h>
#include <lbi.h>
#endif
namespace version {
namespace {
constexpr wchar_t current[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
struct Key {
    HKEY h{};
    ~Key() {
        if (h)
            RegCloseKey(h);
    }
};
struct Module {
    HMODULE h{};
    ~Module() {
        if (h)
            FreeLibrary(h);
    }
};
Text reg(HKEY h, const wchar_t *field) {
    if (!h)
        return {};
    DWORD bytes = 0;
    if (RegGetValueW(h, nullptr, field, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes > 65536 || !bytes)
        return {};
    Text value(bytes / 2 + 1, 0);
    if (RegGetValueW(h, nullptr, field, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS)
        return {};
    value.resize(wcslen(value.c_str()));
    return value;
}
Text decimal(DWORD n) {
    wchar_t digits[10];
    auto end = digits + 10, first = end;
    do {
        *--first = wchar_t(L'0' + n % 10);
        n /= 10;
    } while (n);
    return Text(first, end);
}
Text number(HKEY h, const wchar_t *field) {
    DWORD v{}, n = sizeof(v);
    if (!h || RegGetValueW(h, nullptr, field, RRF_RT_REG_DWORD, nullptr, &v, &n) != ERROR_SUCCESS)
        return {};
    return decimal(v);
}
Text systemFile(const wchar_t *leaf, bool windows = false) {
    wchar_t dir[MAX_PATH];
    auto n = windows ? GetWindowsDirectoryW(dir, MAX_PATH) : GetSystemDirectoryW(dir, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return {};
    return Text(dir, n) + L"\\" + leaf;
}
Text nativeSystemFile(const wchar_t *name) {
#ifndef _WIN64
    BOOL wow = FALSE;
    if (IsWow64Process(GetCurrentProcess(), &wow) && wow) {
        auto dir = systemFile(L"Sysnative", true);
        if (!dir.empty())
            return dir + L"\\" + name;
    }
#endif
    return systemFile(name);
}
class FileStrings {
    std::vector<BYTE> block;

  public:
    explicit FileStrings(const Text &path) {
        DWORD ignored{};
        auto size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
        if (size && size <= 4 * 1024 * 1024) {
            block.resize(size);
            if (!GetFileVersionInfoW(path.c_str(), 0, size, block.data()))
                block.clear();
        }
    }
    Text get(const wchar_t *name) const {
        struct Lang {
            WORD lang, cp;
        };
        Lang *langs = nullptr;
        UINT bytes{};
        if (block.empty() || !VerQueryValueW(block.data(), L"\\VarFileInfo\\Translation",
                                             reinterpret_cast<void **>(&langs), &bytes))
            return {};
        for (UINT i = 0; i < bytes / sizeof(Lang); ++i) {
            constexpr wchar_t hex[] = L"0123456789abcdef";
            Text path = L"\\StringFileInfo\\";
            for (WORD word : {langs[i].lang, langs[i].cp})
                for (int shift = 12; shift >= 0; shift -= 4)
                    path += hex[(word >> shift) & 15];
            path += L'\\';
            path += name;
            wchar_t *s = nullptr;
            UINT n{};
            if (VerQueryValueW(block.data(), path.c_str(), reinterpret_cast<void **>(&s), &n) && s &&
                n && *s)
                return Text(s, wcsnlen_s(s, n));
        }
        return {};
    }
};
Text windowsEdition() {
    auto path = systemFile(L"winbrand.dll");
    if (path.empty())
        return {};
    Module module{LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (!module.h)
        return {};
    using Format = wchar_t *(WINAPI *)(const wchar_t *);
    auto fn = reinterpret_cast<Format>(GetProcAddress(module.h, "BrandingFormatString"));
    if (!fn)
        return {};
    auto p = fn(L"%WINDOWS_LONG%");
    if (!p)
        return {};
    struct Free {
        wchar_t *p;
        ~Free() {
            GlobalFree(p);
        }
    } release{p};
    return *p && *p != L'%' ? Text(p) : Text{};
}
} // namespace
Text branded(Text name) {
    if (name.empty() || !_wcsicmp(name.c_str(), L"ReactOS") || !_wcsicmp(name.c_str(), L"Orosi"))
        return L"Orosi";
    return name;
}
bool isLeewayLabel(const Text &s) {
    // integration.attempt.archtype.channel.yymmdd-hhmm
    auto a = s.find(L'.');
    if (a == Text::npos || !a || s.find_first_not_of(L"0123456789") != a)
        return false;
    auto b = s.find(L'.', a + 1);
    if (b == Text::npos || b == a + 1 || s.find_first_not_of(L"0123456789", a + 1) != b)
        return false;
    auto c = s.find(L'.', b + 1), d = c == Text::npos ? Text::npos : s.find(L'.', c + 1);
    if (c == Text::npos || d == Text::npos || c == b + 1 || d == c + 1 || s.size() - d != 12 ||
        s[d + 7] != L'-')
        return false;
    auto channel = s.substr(c + 1, d - c - 1);
    if (channel != L"ldw_dev" && channel != L"ldw_ci" && channel != L"ldw_lab" && channel != L"ldw_rel")
        return false;
    for (size_t i = d + 1; i < s.size(); ++i)
        if (i != d + 7 && (s[i] < L'0' || s[i] > L'9'))
            return false;
    return true;
}
bool decodeImageVersion(const Text &value, Text &display, Text &stamp) {
    if (value.empty() || value.back() != L')')
        return false;
    auto open = value.rfind(L'(');
    if (open == Text::npos)
        return false;
    auto split = value.find(L' ', open + 1);
    if (split == Text::npos || split <= open + 1 || split + 1 >= value.size() - 1)
        return false;
    display = value.substr(open + 1, split - open - 1);
    stamp = value.substr(split + 1, value.size() - split - 2);
    return true;
}
void splitStage(const Text &value, Text &kind, Text &number) {
    auto space = value.find(L' ');
    kind = value.substr(0, space);
    number = space == Text::npos ? Text{} : value.substr(space + 1);
}
Identity read() {
    Key key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, current, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key.h) !=
        ERROR_SUCCESS)
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, current, 0, KEY_QUERY_VALUE, &key.h);
    FileStrings kernel(nativeSystemFile(L"ntoskrnl.exe"));
    Identity i;
    auto raw = reg(key.h, L"ProductName");
    if (raw.empty())
        raw = kernel.get(L"ProductName");
    i.product = branded(raw);
    i.orosi = i.product == L"Orosi" || i.product.compare(0, 6, L"Orosi ") == 0 ||
              i.product.compare(0, 7, L"LiberNT") == 0;
    if (!i.orosi && (i.product.find(L"Windows") != Text::npos)) {
        auto marketing = windowsEdition();
        if (!marketing.empty())
            i.product = std::move(marketing);
    }
    i.edition = reg(key.h, L"EditionID");
    i.display = reg(key.h, L"DisplayVersion");
    if (i.display.empty())
        i.display = reg(key.h, L"ReleaseId");
    auto major = number(key.h, L"CurrentMajorVersionNumber"),
         minor = number(key.h, L"CurrentMinorVersionNumber");
    i.nt = !major.empty() && !minor.empty() ? major + L"." + minor : reg(key.h, L"CurrentVersion");
    i.ntBuild = reg(key.h, L"CurrentBuildNumber");
    if (i.ntBuild.empty())
        i.ntBuild = reg(key.h, L"CurrentBuild");
    if (i.nt.empty() || i.ntBuild.empty()) {
        OSVERSIONINFOW os{sizeof(os)};
        using Query = LONG(WINAPI *)(OSVERSIONINFOW *);
        auto q =
            reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
        if (q && q(&os) == 0) {
            if (i.nt.empty())
                i.nt = decimal(os.dwMajorVersion) + L"." + decimal(os.dwMinorVersion);
            if (i.ntBuild.empty())
                i.ntBuild = decimal(os.dwBuildNumber);
        }
    }
    i.build = i.ntBuild;
    auto ubr = number(key.h, L"UBR");
    if (!i.build.empty() && !ubr.empty())
        i.build += L"." + ubr;
    i.lbi = reg(key.h, L"LeewayBuildId");
    if (i.lbi.empty())
        i.lbi = kernel.get(L"LeewayBuildId");
    // BuildLabEx is NT-shaped (Orosi version, lab, stamp); the ledger label is BuildLabLbi.
    auto lab = reg(key.h, L"BuildLabLbi");
    if (i.orosi && i.lbi.empty() && isLeewayLabel(lab))
        i.lbi = lab;
    if (i.orosi) {
        // version.rc publishes "NT-version (Orosi-version date-revision)" in system components.
        FileStrings service(nativeSystemFile(L"services.exe"));
        auto value = service.get(L"FileVersion");
        Text stamp;
        if (service.get(L"ProductName") == L"Orosi")
            decodeImageVersion(value, i.display, stamp);
        if (i.lbi.empty())
            i.lbi = service.get(L"LeewayBuildId");
        splitStage(service.get(L"OrosiBuildStage"), i.stage, i.stageNumber);
        auto osBuild = stamp.empty() ? reg(key.h, L"BuildLab") : stamp;
        if (!osBuild.empty())
            i.build = osBuild;
#ifdef OROSI_IN_TREE
        // An executable copied between Orosi images must report the installed image.
        constexpr char label[] = LBI_LABEL, build[] = KERNEL_VERSION_BUILD_STR;
        if (!stamp.empty() && stamp == Text(build, build + sizeof(build) - 1) && !i.lbi.empty() &&
            i.lbi == Text(label, label + sizeof(label) - 1))
            i.display = OROSI_VERSION_FULL_WSTR;
#endif
    }
    if (i.display.empty())
        i.display = i.nt;
    i.servicePack = reg(key.h, L"CSDVersion");
    i.copyright = kernel.get(L"LegalCopyright");
    i.owner = reg(key.h, L"RegisteredOwner");
    i.organization = reg(key.h, L"RegisteredOrganization");
    return i;
}
Text licensePath(bool orosi) {
    auto p = orosi ? systemFile(L"LICENSE.txt", true) : systemFile(L"license.rtf");
    auto attr = GetFileAttributesW(p.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
        return {};
    return p;
}
} // namespace version