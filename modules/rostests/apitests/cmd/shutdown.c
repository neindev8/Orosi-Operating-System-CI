/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for shutdown.exe argument parsing and exit codes
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct _OUTPUT
{
    char *Text;
    DWORD ExitCode;
} OUTPUT;

static BOOL RunShutdown(const char *Args, OUTPUT *Out)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    HANDLE hRead, hWrite;
    char CommandLine[1024];
    size_t Size = 0, Capacity = 65536;
    DWORD Read;

    memset(Out, 0, sizeof(*Out));
    if (!CreatePipe(&hRead, &hWrite, &sa, 0))
        return FALSE;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;

    sprintf(CommandLine, "shutdown.exe %s", Args);
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
    {
        ok(0, "CreateProcessA(%s) failed with %lu\n", CommandLine, GetLastError());
        CloseHandle(hRead);
        CloseHandle(hWrite);
        return FALSE;
    }
    CloseHandle(hWrite);

    Out->Text = malloc(Capacity);
    while (Out->Text && ReadFile(hRead, Out->Text + Size, (DWORD)(Capacity - Size - 1), &Read, NULL) && Read)
    {
        Size += Read;
        if (Capacity - Size < 4096)
        {
            Capacity *= 2;
            Out->Text = realloc(Out->Text, Capacity);
        }
    }
    CloseHandle(hRead);
    WaitForSingleObject(pi.hProcess, 30000);
    GetExitCodeProcess(pi.hProcess, &Out->ExitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (!Out->Text)
        return FALSE;
    Out->Text[Size] = 0;
    return TRUE;
}

static void FreeOutput(OUTPUT *Out)
{
    free(Out->Text);
    memset(Out, 0, sizeof(*Out));
}

static void TestParseRejections(void)
{
    // each of these prints the usage and exits 1 (Windows 11 26100 verified; /? exits 1 there too)
    static const char *Tests[] =
    {
        "/?",
        "/bogus",
        "/hybrid",
        "/soft",
        "/sg",
        "/fw",
        "/t",
        "/t abc",
        "/t 5x",
        "/t -5",
        "/t 315360001",
        "/t 999999999999",
        "/t 600",
        "/t 600 /f",
        "/d p:1:1",
        "/c test",
        "/e",
        "/hybrid /s",
        "/s /t abc",
        "-bogus",
    };
    OUTPUT Out;

    for (int t = 0; t < _countof(Tests); t++)
    {
        if (!RunShutdown(Tests[t], &Out))
            continue;
        ok(Out.ExitCode == 1, "'%s': exit code %lu\n", Tests[t], Out.ExitCode);
        ok(Out.Text && strstr(Out.Text, "Usage: shutdown") != NULL,
           "'%s': usage not printed: '%s'\n", Tests[t], Out.Text ? Out.Text : "");
        FreeOutput(&Out);
    }
}

static void TestParseAcceptances(void)
{
    static const struct { const char *Args; DWORD ExitCode; BOOL Empty; } Tests[] =
    {
        // no arguments: usage, success
        { "", 0, FALSE },
        // bare modifiers without an action are a silent no-op
        { "/f", 0, TRUE },
        // ERROR_NO_SHUTDOWN_IN_PROGRESS (1116) is returned raw, as on Windows 11
        { "/a", 1116, FALSE },
    };
    OUTPUT Out;

    for (int t = 0; t < _countof(Tests); t++)
    {
        if (!RunShutdown(Tests[t].Args, &Out))
            continue;
        ok(Out.ExitCode == Tests[t].ExitCode, "'%s': exit code %lu, expected %lu\n",
           Tests[t].Args, Out.ExitCode, Tests[t].ExitCode);
        if (Tests[t].Empty)
        {
            ok(Out.Text && Out.Text[0] == 0, "'%s': expected no output, got '%s'\n",
               Tests[t].Args, Out.Text ? Out.Text : "");
        }
        else if (!strcmp(Tests[t].Args, ""))
        {
            ok(Out.Text && strstr(Out.Text, "Usage: shutdown") != NULL,
               "'': usage not printed: '%s'\n", Out.Text ? Out.Text : "");
        }
        FreeOutput(&Out);
    }
}

START_TEST(shutdown)
{
    TestParseRejections();
    TestParseAcceptances();
}
