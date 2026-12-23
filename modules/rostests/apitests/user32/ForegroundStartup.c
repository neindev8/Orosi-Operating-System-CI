/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test the foreground right of a process started by the foreground process
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "precomp.h"

#define READY_EVENT L"ForegroundStartupReady"
#define SHOW_EVENT L"ForegroundStartupShow"

static HWND CreateTestWindow(void)
{
    return CreateWindowExW(0, L"static", L"ForegroundStartup", WS_OVERLAPPEDWINDOW,
                           100, 100, 200, 100, NULL, NULL, GetModuleHandleW(NULL), NULL);
}

static void PumpMessages(void)
{
    MSG msg;

    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
}

static int RunChild(void)
{
    HWND hwnd = CreateTestWindow();
    int ret;

    if (!hwnd)
        return 2;
    ShowWindow(hwnd, SW_SHOWNORMAL);
    PumpMessages();
    ret = (GetForegroundWindow() == hwnd) ? 0 : 1;
    DestroyWindow(hwnd);
    return ret;
}

/* Connects to user32, then shows its window only when the parent has sent its input */
static int RunLateChild(void)
{
    HANDLE hReady = OpenEventW(EVENT_MODIFY_STATE, FALSE, READY_EVENT);
    HANDLE hShow = OpenEventW(SYNCHRONIZE, FALSE, SHOW_EVENT);

    PumpMessages();
    if (!hReady || !hShow || !SetEvent(hReady) || WaitForSingleObject(hShow, 30000) != WAIT_OBJECT_0)
        return 3;
    return RunChild();
}

static DWORD StartLateChild(const char *Program, BOOL SendKey)
{
    HANDLE hReady = CreateEventW(NULL, TRUE, FALSE, READY_EVENT);
    HANDLE hShow = CreateEventW(NULL, TRUE, FALSE, SHOW_EVENT);
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi = { 0 };
    char cmdline[MAX_PATH + 32];
    INPUT Input[2];
    DWORD code = 0xdeadbeef;

    sprintf(cmdline, "\"%s\" ForegroundStartup latechild", Program);
    ok(CreateProcessA(NULL, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi),
       "CreateProcessA failed, error %lu\n", GetLastError());
    if (pi.hProcess)
    {
        ok(WaitForSingleObject(hReady, 30000) == WAIT_OBJECT_0, "The child did not get ready\n");
        if (SendKey)
        {
            ZeroMemory(Input, sizeof(Input));
            Input[0].type = Input[1].type = INPUT_KEYBOARD;
            Input[0].ki.wVk = Input[1].ki.wVk = 'B';
            Input[1].ki.dwFlags = KEYEVENTF_KEYUP;
            ok(SendInput(2, Input, sizeof(INPUT)) == 2, "SendInput failed, error %lu\n", GetLastError());
        }
        PumpMessages();
        SetEvent(hShow);
        WaitForSingleObject(pi.hProcess, 30000);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    CloseHandle(hReady);
    CloseHandle(hShow);
    return code;
}

START_TEST(ForegroundStartup)
{
    char **test_argv;
    int argc = winetest_get_mainargs(&test_argv);
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi = { 0 };
    char cmdline[MAX_PATH + 32];
    DWORD code = 0xdeadbeef;
    HWND hwnd;

    if (argc >= 3 && !strcmp(test_argv[2], "child"))
        ExitProcess(RunChild());
    if (argc >= 3 && !strcmp(test_argv[2], "latechild"))
        ExitProcess(RunLateChild());

    ok(GetProcAddress(GetModuleHandleW(L"user32.dll"), "ConsoleControl") != NULL,
       "ConsoleControl is not exported\n");

    hwnd = CreateTestWindow();
    ok(hwnd != NULL, "CreateWindowExW failed, error %lu\n", GetLastError());
    if (!hwnd)
        return;
    ShowWindow(hwnd, SW_SHOWNORMAL);
    PumpMessages();
    if (GetForegroundWindow() != hwnd)
    {
        skip("The test process is not the foreground process\n");
        DestroyWindow(hwnd);
        return;
    }

    sprintf(cmdline, "\"%s\" ForegroundStartup child", test_argv[0]);
    ok(CreateProcessA(NULL, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi),
       "CreateProcessA failed, error %lu\n", GetLastError());
    if (pi.hProcess)
    {
        WaitForSingleObject(pi.hProcess, 30000);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    ok(code == 0, "A process started by the foreground process did not get the foreground, code %lu\n", code);

    SetForegroundWindow(hwnd);
    PumpMessages();
    code = StartLateChild(test_argv[0], FALSE);
    ok(code == 0, "A late window without input in between did not get the foreground, code %lu\n", code);

    SetForegroundWindow(hwnd);
    PumpMessages();
    ok(GetForegroundWindow() == hwnd, "The test window is not the foreground window\n");
    code = StartLateChild(test_argv[0], TRUE);
    ok(code == 1, "A late window took the foreground after a key press in another program, code %lu\n", code);

    DestroyWindow(hwnd);
}
