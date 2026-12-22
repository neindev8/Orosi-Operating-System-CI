/*
 * PROJECT:     LiberNT Settings tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Repeated Wi-Fi failure notifications yield one visible error per network
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <cstdio>
#include "../wififail.h"

static int g_failures;

#define CHECK(cond) \
    do { if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); g_failures++; } } while (0)

int main()
{
    WifiFailureTracker tracker;
    unsigned long reason = 0;
    int redraws = 0;

    for (int i = 0; i < 200; i++)
        redraws += tracker.Record(L"casadeNE", 0x00028002) ? 1 : 0;
    CHECK(redraws == 1);
    CHECK(tracker.Find(L"casadeNE", &reason) && reason == 0x00028002);
    CHECK(!tracker.Find(L"other", NULL));

    CHECK(tracker.Record(L"casadeNE", 0x00038002));
    CHECK(tracker.Find(L"casadeNE", &reason) && reason == 0x00038002);
    CHECK(!tracker.Record(L"casadeNE", 0x00038002));

    CHECK(tracker.Record(L"other", 1));
    CHECK(tracker.Clear(L"casadeNE"));
    CHECK(!tracker.Clear(L"casadeNE"));
    CHECK(!tracker.Find(L"casadeNE", NULL));
    CHECK(tracker.Find(L"other", NULL));

    CHECK(tracker.ClearAll());
    CHECK(!tracker.ClearAll());
    CHECK(!tracker.Find(L"other", NULL));

    bool win32 = false;
    CHECK(tracker.Record(L"casadeNE", 1225, true));
    CHECK(tracker.Find(L"casadeNE", &reason, &win32) && reason == 1225 && win32);
    CHECK(tracker.Record(L"casadeNE", 1225, false));
    CHECK(tracker.Find(L"casadeNE", &reason, &win32) && !win32);
    CHECK(tracker.Record(L"caf\x00e9 \x2615", 7));
    CHECK(tracker.Find(L"caf\x00e9 \x2615", NULL));
    CHECK(tracker.Clear(L"caf\x00e9 \x2615"));
    CHECK(tracker.Record(L"casadeNE", 5));
    CHECK(tracker.Find(L"casadeNE", NULL));

    if (g_failures)
        return 1;
    std::printf("wififail_test: ok\n");
    return 0;
}
