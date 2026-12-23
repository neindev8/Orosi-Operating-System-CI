/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1+ (https://spdx.org/licenses/LGPL-2.1+)
 * PURPOSE:     Tests for Get/SetWindowPlacement
 * COPYRIGHT:   Copyright 2024 Katayama Hirofumi MZ <katayama.hirofumi.mz@gmail.com>
 */

#include "precomp.h"

static BOOL s_bLimitSize;

static LRESULT CALLBACK
MaxWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (uMsg == WM_GETMINMAXINFO && s_bLimitSize)
    {
        PMINMAXINFO pInfo = (PMINMAXINFO)lParam;

        pInfo->ptMaxSize.x = 400;
        pInfo->ptMaxSize.y = 300;
        pInfo->ptMaxPosition.x = 30;
        pInfo->ptMaxPosition.y = 40;
        return 0;
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

/* Sets ptMaxPosition of a maximized window and checks where the window is afterwards */
static void
TestMaximized(DWORD style, HWND hwndParent, BOOL bLimit, LONG x, LONG y, BOOL bMoves)
{
    HWND hwnd;
    WINDOWPLACEMENT wndpl = { sizeof(wndpl) };
    RECT rcBefore, rcAfter;
    POINT ptExpected;

    s_bLimitSize = bLimit;
    hwnd = CreateWindowW(L"MaxPlacementTest", L"Max", style | WS_VISIBLE, 20, 20, 200, 150,
                         hwndParent, NULL, GetModuleHandleW(NULL), NULL);
    ok(hwnd != NULL, "CreateWindowW failed\n");
    ShowWindow(hwnd, SW_SHOWMAXIMIZED);
    GetWindowRect(hwnd, &rcBefore);

    ok_int(GetWindowPlacement(hwnd, &wndpl), TRUE);
    if (!hwndParent && !bLimit)
    {
        ok_int(wndpl.ptMaxPosition.x, -1);
        ok_int(wndpl.ptMaxPosition.y, -1);
    }
    wndpl.ptMaxPosition.x = x;
    wndpl.ptMaxPosition.y = y;
    ok_int(SetWindowPlacement(hwnd, &wndpl), TRUE);
    GetWindowRect(hwnd, &rcAfter);

    ptExpected.x = bMoves ? x : rcBefore.left;
    ptExpected.y = bMoves ? y : rcBefore.top;
    if (bMoves && hwndParent)
        ClientToScreen(hwndParent, &ptExpected);
    ok(rcAfter.left == ptExpected.x && rcAfter.top == ptExpected.y,
       "style 0x%lx limit %d (%ld,%ld): window at %ld,%ld, expected %ld,%ld\n",
       style, bLimit, x, y, rcAfter.left, rcAfter.top, ptExpected.x, ptExpected.y);
    ok(rcAfter.right - rcAfter.left == rcBefore.right - rcBefore.left &&
       rcAfter.bottom - rcAfter.top == rcBefore.bottom - rcBefore.top, "size changed\n");
    ok_int(IsZoomed(hwnd), TRUE);

    DestroyWindow(hwnd);
    s_bLimitSize = FALSE;
}

static void
Test_MaxPosition(void)
{
    WNDCLASSW wc = { 0 };
    HWND hwndParent;

    wc.lpfnWndProc = MaxWndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"MaxPlacementTest";
    ok(RegisterClassW(&wc) != 0, "RegisterClassW failed\n");

    TestMaximized(WS_OVERLAPPEDWINDOW, NULL, FALSE, -1, -1, FALSE);
    TestMaximized(WS_OVERLAPPEDWINDOW, NULL, FALSE, 0, 0, FALSE);
    TestMaximized(WS_OVERLAPPEDWINDOW, NULL, FALSE, 50, 60, FALSE);
    TestMaximized(WS_POPUP, NULL, FALSE, 50, 60, FALSE);
    TestMaximized(WS_POPUP | WS_CAPTION, NULL, FALSE, 50, 60, FALSE);

    TestMaximized(WS_OVERLAPPEDWINDOW, NULL, TRUE, -1, -1, FALSE);
    TestMaximized(WS_OVERLAPPEDWINDOW, NULL, TRUE, 0, 0, TRUE);
    TestMaximized(WS_OVERLAPPEDWINDOW, NULL, TRUE, 50, 60, TRUE);

    hwndParent = CreateWindowW(L"MaxPlacementTest", L"Parent", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               100, 100, 400, 300, NULL, NULL, wc.hInstance, NULL);
    TestMaximized(WS_CHILD | WS_CAPTION | WS_THICKFRAME, hwndParent, FALSE, -1, -1, FALSE);
    TestMaximized(WS_CHILD | WS_CAPTION | WS_THICKFRAME, hwndParent, FALSE, 50, 60, TRUE);
    TestMaximized(WS_CHILD | WS_CAPTION | WS_THICKFRAME, hwndParent, FALSE, 3000, 3000, TRUE);
    DestroyWindow(hwndParent);
    UnregisterClassW(L"MaxPlacementTest", wc.hInstance);
}

START_TEST(SetWindowPlacement)
{
    HWND hwnd;
    WINDOWPLACEMENT wndpl;
    BOOL ret;

    hwnd = CreateWindowW(L"BUTTON", L"Button", WS_POPUPWINDOW, 0, 0, 100, 100,
                         NULL, NULL, GetModuleHandleW(NULL), NULL);

    SetLastError(0xDEADFACE);
    wndpl.length = 0xFFFF;
    ret = GetWindowPlacement(hwnd, &wndpl);
    ok_int(ret, TRUE);
    ok_err(0xDEADFACE);

    SetLastError(0xDEADFACE);
    wndpl.length = sizeof(wndpl);
    ret = GetWindowPlacement(hwnd, &wndpl);
    ok_int(ret, TRUE);
    ok_err(0xDEADFACE);

    SetLastError(0xDEADFACE);
    wndpl.length = 0xFFFF;
    ret = SetWindowPlacement(hwnd, &wndpl);
    ok_int(ret, FALSE);
    ok_err(ERROR_INVALID_PARAMETER);

    SetLastError(0xDEADFACE);
    wndpl.length = sizeof(wndpl);
    ret = SetWindowPlacement(hwnd, &wndpl);
    ok_int(ret, TRUE);
    ok_err(ERROR_SUCCESS);

    DestroyWindow(hwnd);

    Test_MaxPosition();
}
