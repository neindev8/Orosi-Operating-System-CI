/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     A top-level window shown by a foreground-eligible process must
 *              become active and focused and must not receive a spurious
 *              WM_ACTIVATE(WA_INACTIVE) right after being shown.
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include "precomp.h"

static INT s_nDeactivate = 0;

static LRESULT CALLBACK
FocusAfterShowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (uMsg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)
        s_nDeactivate++;
    return DefWindowProcA(hwnd, uMsg, wParam, lParam);
}

START_TEST(FocusAfterShow)
{
    WNDCLASSA wc;
    HWND hwnd;
    MSG msg;
    DWORD t0;

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = FocusAfterShowProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "FocusAfterShowTest";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassA(&wc))
    {
        skip("RegisterClassA failed\n");
        return;
    }

    hwnd = CreateWindowA("FocusAfterShowTest", "FocusAfterShow",
                         WS_OVERLAPPEDWINDOW, 100, 100, 320, 240,
                         NULL, NULL, wc.hInstance, NULL);
    if (!hwnd)
    {
        skip("CreateWindowA failed\n");
        return;
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    t0 = GetTickCount();
    for (;;)
    {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (GetTickCount() - t0 >= 2000)
            break;
        Sleep(50);
    }

    ok(GetActiveWindow() == hwnd, "GetActiveWindow() = %p, expected %p\n",
       GetActiveWindow(), hwnd);
    ok(GetFocus() == hwnd, "GetFocus() = %p, expected %p\n", GetFocus(), hwnd);
    if (GetForegroundWindow() != GetShellWindow() && GetForegroundWindow() != NULL)
        ok(GetForegroundWindow() == hwnd, "GetForegroundWindow() = %p, expected %p\n",
           GetForegroundWindow(), hwnd);
    else
        skip("test process was not started by the foreground process\n");
    ok(s_nDeactivate == 0, "got %d spurious WM_ACTIVATE(WA_INACTIVE)\n", s_nDeactivate);

    DestroyWindow(hwnd);
    UnregisterClassA("FocusAfterShowTest", wc.hInstance);
}
