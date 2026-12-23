/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     A device removal broadcast must not stall the notification area
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <winuser.h>
#include <dbt.h>

START_TEST(broadcast)
{
    int i;

    for (i = 0; i < 5; i++)
    {
        DWORD_PTR Result = 0;
        DWORD Start = GetTickCount();
        LRESULT Ret = SendMessageTimeoutW(HWND_BROADCAST, WM_DEVICECHANGE, DBT_DEVICEREMOVECOMPLETE, 0,
                                          SMTO_ABORTIFHUNG, 30000, &Result);
        DWORD Elapsed = GetTickCount() - Start;

        trace("removal broadcast %d answered in %lu ms\n", i, Elapsed);
        ok(Ret != 0, "broadcast %d did not complete\n", i);
        ok(Elapsed < 3000, "broadcast %d took %lu ms\n", i, Elapsed);
    }
}
