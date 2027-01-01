/*
 * PROJECT:     LiberNT
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests that SetIpTTL and SetIpStatistics do not report a change
 *              they did not make
 * COPYRIGHT:   Copyright 2027 LiberNT contributors
 */

#include <apitest.h>

#include <windows.h>
#include <iphlpapi.h>

/* Both tests below assert a contract rather than a particular return value:
 * a call that reports success must have changed what it says it changed, and a
 * call that refuses must have changed nothing. That holds on Windows whether or
 * not Windows implements these two, and it is what a stub returning NO_ERROR
 * while doing nothing breaks. The default TTL is read back with
 * GetIpStatistics, which reads the NSI compartment row rather than any cached
 * copy of what was written. */

static
BOOL
ReadStats(
    _Out_ MIB_IPSTATS *Stats)
{
    DWORD Error = GetIpStatistics(Stats);

    ok(Error == NO_ERROR, "GetIpStatistics returned %lu\n", Error);
    return Error == NO_ERROR;
}

START_TEST(SetIpTTL)
{
    MIB_IPSTATS Before, After;
    DWORD Error;
    UINT Wanted;

    if (!ReadStats(&Before))
        return;

    /* A value the default TTL is not already, so that "changed" is visible. */
    Wanted = (Before.dwDefaultTTL == 64) ? 32 : 64;

    Error = SetIpTTL(Wanted);
    if (!ReadStats(&After))
        return;

    if (Error == NO_ERROR)
    {
        ok(After.dwDefaultTTL == Wanted,
           "SetIpTTL(%u) reported success and the default TTL is %lu\n",
           Wanted, After.dwDefaultTTL);

        /* Put it back, and only then, because it was really changed. */
        Error = SetIpTTL(Before.dwDefaultTTL);
        ok(Error == NO_ERROR, "restoring the default TTL returned %lu\n", Error);
    }
    else
    {
        ok(After.dwDefaultTTL == Before.dwDefaultTTL,
           "SetIpTTL(%u) returned %lu and the default TTL moved from %lu to %lu\n",
           Wanted, Error, Before.dwDefaultTTL, After.dwDefaultTTL);
    }
}

START_TEST(SetIpStatistics)
{
    MIB_IPSTATS Before, After, Row;
    DWORD Error;

    Error = SetIpStatistics(NULL);
    ok(Error != NO_ERROR,
       "SetIpStatistics(NULL) returned success\n");

    if (!ReadStats(&Before))
        return;

    /* Only the two fields this call is documented to take, and a forwarding
     * value that is not the current one. */
    ZeroMemory(&Row, sizeof(Row));
    Row.dwForwarding = (Before.dwForwarding == MIB_IP_FORWARDING)
                       ? MIB_IP_NOT_FORWARDING : MIB_IP_FORWARDING;
    Row.dwDefaultTTL = (Before.dwDefaultTTL == 64) ? 32 : 64;

    Error = SetIpStatistics(&Row);
    if (!ReadStats(&After))
        return;

    if (Error == NO_ERROR)
    {
        ok(After.dwForwarding == Row.dwForwarding,
           "SetIpStatistics reported success and forwarding is %lu, not %lu\n",
           After.dwForwarding, Row.dwForwarding);
        ok(After.dwDefaultTTL == Row.dwDefaultTTL,
           "SetIpStatistics reported success and the default TTL is %lu, not %lu\n",
           After.dwDefaultTTL, Row.dwDefaultTTL);

        Row.dwForwarding = Before.dwForwarding;
        Row.dwDefaultTTL = Before.dwDefaultTTL;
        Error = SetIpStatistics(&Row);
        ok(Error == NO_ERROR, "restoring the statistics returned %lu\n", Error);
    }
    else
    {
        ok(After.dwForwarding == Before.dwForwarding,
           "SetIpStatistics returned %lu and forwarding moved from %lu to %lu\n",
           Error, Before.dwForwarding, After.dwForwarding);
        ok(After.dwDefaultTTL == Before.dwDefaultTTL,
           "SetIpStatistics returned %lu and the default TTL moved from %lu to %lu\n",
           Error, Before.dwDefaultTTL, After.dwDefaultTTL);
    }
}
