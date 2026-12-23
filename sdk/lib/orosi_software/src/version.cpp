/*
 * PROJECT:     Orosi software management
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Version order for Windows Installer, dotted numeric and natural text versions
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "detail.h"

#include <cwctype>

namespace orosi::software {

namespace {

bool is_digit(wchar_t c) { return c >= L'0' && c <= L'9'; }

bool parse_number(std::wstring_view text, std::uint64_t limit, std::uint64_t& value)
{
    if (text.empty())
        return false;
    value = 0;
    for (wchar_t c : text)
    {
        if (!is_digit(c))
            return false;
        std::uint64_t digit = static_cast<std::uint64_t>(c - L'0');
        if (value > (limit - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    return true;
}

bool split_dotted(std::wstring_view text, std::vector<std::wstring_view>& parts)
{
    parts.clear();
    size_t start = 0;
    for (;;)
    {
        size_t dot = text.find(L'.', start);
        parts.push_back(text.substr(start, dot == std::wstring_view::npos ? std::wstring_view::npos : dot - start));
        if (dot == std::wstring_view::npos)
            return true;
        start = dot + 1;
    }
}

VersionOrder order(std::uint64_t a, std::uint64_t b)
{
    return a < b ? VersionOrder::less : a > b ? VersionOrder::greater : VersionOrder::equal;
}

VersionOrder compare_numeric_lists(const std::vector<std::uint64_t>& a, const std::vector<std::uint64_t>& b)
{
    size_t n = a.size() > b.size() ? a.size() : b.size();
    for (size_t i = 0; i < n; i++)
    {
        VersionOrder o = order(i < a.size() ? a[i] : 0, i < b.size() ? b[i] : 0);
        if (o != VersionOrder::equal)
            return o;
    }
    return VersionOrder::equal;
}

bool parse_dotted(std::wstring_view text, std::vector<std::uint64_t>& out)
{
    std::vector<std::wstring_view> parts;
    split_dotted(text, parts);
    out.clear();
    for (std::wstring_view p : parts)
    {
        std::uint64_t v;
        if (!parse_number(p, UINT64_MAX, v))
            return false;
        out.push_back(v);
    }
    return true;
}

/* MSI ProductVersion: major.minor.build, at most 255.255.65535; a fourth field is ignored by the installer. */
bool parse_msi(std::wstring_view text, std::vector<std::uint64_t>& out)
{
    static constexpr std::uint64_t limits[] = {255, 255, 65535, 65535};
    std::vector<std::wstring_view> parts;
    split_dotted(text, parts);
    if (parts.empty() || parts.size() > 4)
        return false;
    out.clear();
    for (size_t i = 0; i < parts.size(); i++)
    {
        std::uint64_t v;
        if (!parse_number(parts[i], limits[i], v))
            return false;
        if (i < 3)
            out.push_back(v);
    }
    return true;
}

struct Run {
    bool number;
    std::wstring_view text;
};

std::vector<Run> runs_of(std::wstring_view text)
{
    std::vector<Run> runs;
    size_t i = 0;
    while (i < text.size())
    {
        bool number = is_digit(text[i]);
        size_t j = i;
        while (j < text.size() && is_digit(text[j]) == number)
            j++;
        runs.push_back({number, text.substr(i, j - i)});
        i = j;
    }
    return runs;
}

VersionOrder compare_digit_runs(std::wstring_view a, std::wstring_view b)
{
    while (a.size() > 1 && a.front() == L'0')
        a.remove_prefix(1);
    while (b.size() > 1 && b.front() == L'0')
        b.remove_prefix(1);
    if (a.size() != b.size())
        return a.size() < b.size() ? VersionOrder::less : VersionOrder::greater;
    int c = a.compare(b);
    return c < 0 ? VersionOrder::less : c > 0 ? VersionOrder::greater : VersionOrder::equal;
}

VersionOrder ordinal(std::wstring_view a, std::wstring_view b, bool ignore_case)
{
    int r = CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), ignore_case);
    return r == CSTR_LESS_THAN ? VersionOrder::less : r == CSTR_GREATER_THAN ? VersionOrder::greater
         : r == CSTR_EQUAL ? VersionOrder::equal : VersionOrder::unordered;
}

VersionOrder compare_natural(std::wstring_view a, std::wstring_view b)
{
    std::vector<Run> ra = runs_of(a), rb = runs_of(b);
    if (ra.empty() || rb.empty() || ra.size() != rb.size())
        return VersionOrder::unordered;
    for (size_t i = 0; i < ra.size(); i++)
    {
        if (ra[i].number != rb[i].number)
            return VersionOrder::unordered;
        VersionOrder o = ra[i].number ? compare_digit_runs(ra[i].text, rb[i].text) : ordinal(ra[i].text, rb[i].text, true);
        if (o != VersionOrder::equal)
            return ra[i].number ? o : VersionOrder::unordered;
    }
    return ordinal(a, b, false);
}

} // namespace

VersionOrder compare_versions(std::wstring_view a, std::wstring_view b, VersionScheme scheme) noexcept
{
    try
    {
        std::vector<std::uint64_t> va, vb;
        switch (scheme)
        {
        case VersionScheme::windows_installer:
            if (!parse_msi(a, va) || !parse_msi(b, vb))
                return VersionOrder::unordered;
            return compare_numeric_lists(va, vb);
        case VersionScheme::dotted_numeric:
            if (!parse_dotted(a, va) || !parse_dotted(b, vb))
                return VersionOrder::unordered;
            return compare_numeric_lists(va, vb);
        case VersionScheme::natural_text:
            return compare_natural(a, b);
        }
    }
    catch (...)
    {
    }
    return VersionOrder::unordered;
}

} // namespace orosi::software
