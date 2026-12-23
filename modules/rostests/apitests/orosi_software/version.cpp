/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Software management version order for the three schemes
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <orosi/software.h>

#include <apitest.h>

using namespace orosi::software;

namespace
{

struct Case {
    const wchar_t* a;
    const wchar_t* b;
    VersionScheme scheme;
    VersionOrder expected;
};

const char* name_of(VersionOrder o)
{
    switch (o)
    {
    case VersionOrder::less: return "less";
    case VersionOrder::equal: return "equal";
    case VersionOrder::greater: return "greater";
    default: return "unordered";
    }
}

} // namespace

START_TEST(version)
{
    using S = VersionScheme;
    using O = VersionOrder;
    static const Case cases[] = {
        {L"1.2.3", L"1.2.4", S::windows_installer, O::less},
        {L"1.2.3.4", L"1.2.3.9", S::windows_installer, O::equal},
        {L"255.255.65535", L"255.255.65534", S::windows_installer, O::greater},
        {L"256.0.0", L"1.0.0", S::windows_installer, O::unordered},
        {L"1.0.65536", L"1.0.0", S::windows_installer, O::unordered},
        {L"1..2", L"1.2", S::windows_installer, O::unordered},
        {L"1.2.3.4.5", L"1.2.3", S::windows_installer, O::unordered},
        {L"10.0", L"9.9", S::dotted_numeric, O::greater},
        {L"1.0", L"1.0.0.0", S::dotted_numeric, O::equal},
        {L"1.01", L"1.1", S::dotted_numeric, O::equal},
        {L"18446744073709551615", L"18446744073709551614", S::dotted_numeric, O::greater},
        {L"18446744073709551616", L"1", S::dotted_numeric, O::unordered},
        {L"1.0-beta", L"1.0", S::dotted_numeric, O::unordered},
        {L"", L"1", S::dotted_numeric, O::unordered},
        {L"build 10", L"build 9", S::natural_text, O::greater},
        {L"Release 2a", L"release 2a", S::natural_text, O::less},
        {L"v1.10", L"v1.9", S::natural_text, O::greater},
        {L"1.0 beta", L"1.0 rc", S::natural_text, O::unordered},
        {L"1.0", L"1.0.1", S::natural_text, O::unordered},
        {L"abc", L"123", S::natural_text, O::unordered},
        {L"007", L"7", S::natural_text, O::less},
    };

    for (const Case& c : cases)
    {
        VersionOrder got = compare_versions(c.a, c.b, c.scheme);
        ok(got == c.expected, "'%ls' vs '%ls' (scheme %d): %s, expected %s\n", c.a, c.b, static_cast<int>(c.scheme),
           name_of(got), name_of(c.expected));
    }
}
