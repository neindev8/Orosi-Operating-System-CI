/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for tasklist.exe output formats
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define MAX_LINES  4096
#define MAX_FIELDS 16

typedef struct _OUTPUT
{
    char *Text;
    char *Lines[MAX_LINES];
    int LineCount;
    DWORD ExitCode;
} OUTPUT;

static DWORD s_Pid;
static char s_PidText[16];

static BOOL RunTasklist(const char *Args, OUTPUT *Out)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    HANDLE hRead, hWrite;
    char CommandLine[1024];
    size_t Size = 0, Capacity = 65536;
    DWORD Read;
    char *p;

    memset(Out, 0, sizeof(*Out));
    if (!CreatePipe(&hRead, &hWrite, &sa, 0))
        return FALSE;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;

    sprintf(CommandLine, "tasklist.exe %s", Args);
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

    // split into lines, dropping CR
    for (p = Out->Text; *p && Out->LineCount < MAX_LINES; )
    {
        char *End = strchr(p, '\n');
        Out->Lines[Out->LineCount++] = p;
        if (!End)
            break;
        *End = 0;
        if (End > p && End[-1] == '\r')
            End[-1] = 0;
        p = End + 1;
    }
    return TRUE;
}

static void FreeOutput(OUTPUT *Out)
{
    free(Out->Text);
    memset(Out, 0, sizeof(*Out));
}

static void MakeSeparator(char *Buffer, const int *Widths, int Count)
{
    char *p = Buffer;
    for (int i = 0; i < Count; i++)
    {
        if (i)
            *p++ = ' ';
        memset(p, '=', Widths[i]);
        p += Widths[i];
    }
    *p = 0;
}

static int ParseCsv(const char *Line, char Fields[MAX_FIELDS][512])
{
    int Count = 0;

    while (*Line == '"' && Count < MAX_FIELDS)
    {
        size_t Length = 0;
        Line++;
        while (*Line)
        {
            if (*Line == '"')
            {
                if (Line[1] != '"')
                    break;
                Line++;
            }
            if (Length < 511)
                Fields[Count][Length++] = *Line;
            Line++;
        }
        Fields[Count++][Length] = 0;
        if (*Line != '"')
            return -1;
        Line++;
        if (!*Line)
            return Count;
        if (*Line != ',')
            return -1;
        Line++;
    }
    return *Line ? -1 : Count;
}

static BOOL IsCpuTime(const char *Text)
{
    const char *p = Text;
    if (!isdigit((unsigned char)*p))
        return FALSE;
    while (isdigit((unsigned char)*p))
        p++;
    return p[0] == ':' && isdigit((unsigned char)p[1]) && isdigit((unsigned char)p[2]) &&
           p[3] == ':' && isdigit((unsigned char)p[4]) && isdigit((unsigned char)p[5]) && !p[6];
}

static int CountRows(OUTPUT *Out)
{
    int Rows = 0;
    for (int i = 0; i < Out->LineCount; i++)
    {
        if (Out->Lines[i][0] == '"')
            Rows++;
    }
    return Rows;
}

// Returns the only CSV row of the output, or NULL
static const char *SingleRow(int Line, OUTPUT *Out)
{
    const char *Row = NULL;
    int Rows = CountRows(Out);

    ok_(__FILE__, Line)(Rows == 1, "expected 1 row, got %d\n", Rows);
    for (int i = 0; i < Out->LineCount; i++)
    {
        if (Out->Lines[i][0] == '"')
        {
            Row = Out->Lines[i];
            break;
        }
    }
    return (Rows == 1) ? Row : NULL;
}

static void TestTableHeaders(void)
{
    static const int Default[] = { 25, 8, 16, 11, 12 };
    static const int Verbose[] = { 25, 8, 16, 11, 12, 15, 50, 12, 72 };
    static const int List[] = { 25, 8, 45 };
    static const struct { const char *Args; const int *Widths; int Count; int RowLength; } Tests[] =
    {
        { "",       Default, _countof(Default), 76 },
        { "/V",     Verbose, _countof(Verbose), 229 },
        { "/SVC",   List,    _countof(List),    80 },
        { "/M",     List,    _countof(List),    80 },
        { "/FO TABLE", Default, _countof(Default), 76 },
    };
    char Separator[512], Args[128];
    OUTPUT Out;

    for (int t = 0; t < _countof(Tests); t++)
    {
        MakeSeparator(Separator, Tests[t].Widths, Tests[t].Count);

        if (!RunTasklist(Tests[t].Args, &Out))
            continue;
        ok(Out.ExitCode == 0, "'%s': exit code %lu\n", Tests[t].Args, Out.ExitCode);
        ok(Out.LineCount > 3, "'%s': %d lines\n", Tests[t].Args, Out.LineCount);
        if (Out.LineCount > 3)
        {
            ok(Out.Lines[0][0] == 0, "'%s': first line '%s'\n", Tests[t].Args, Out.Lines[0]);
            ok(!strcmp(Out.Lines[2], Separator), "'%s': separator '%s'\n", Tests[t].Args, Out.Lines[2]);
        }
        // every row, and every wrapped continuation line, has the full table width
        for (int i = 3; i < Out.LineCount; i++)
        {
            if (Out.Lines[i][0])
                ok((int)strlen(Out.Lines[i]) == Tests[t].RowLength, "'%s': line %d length %u: '%s'\n",
                   Tests[t].Args, i, (unsigned)strlen(Out.Lines[i]), Out.Lines[i]);
        }
        FreeOutput(&Out);

        // /NH keeps the leading blank line and drops the header
        sprintf(Args, "%s /NH /FI \"PID eq %s\"", Tests[t].Args, s_PidText);
        if (!RunTasklist(Args, &Out))
            continue;
        ok(Out.ExitCode == 0, "'%s': exit code %lu\n", Args, Out.ExitCode);
        ok(Out.LineCount >= 2 && Out.Lines[0][0] == 0, "'%s': unexpected start\n", Args);
        if (Out.LineCount >= 2)
        {
            ok(!_strnicmp(Out.Lines[1], "cmd_apitest.exe", 15), "'%s': row '%s'\n", Args, Out.Lines[1]);
            ok((int)strlen(Out.Lines[1]) == Tests[t].RowLength, "'%s': row length %u\n", Args, (unsigned)strlen(Out.Lines[1]));
        }
        FreeOutput(&Out);
    }
}

static void TestCsv(void)
{
    static const struct { const char *Mode; int Fields; } Tests[] =
    {
        { "",     5 },
        { "/V",   9 },
        { "/SVC", 3 },
        { "/M",   3 },
    };
    char Fields[MAX_FIELDS][512], Args[128];
    const char *Row;
    OUTPUT Out;
    int Count;

    for (int t = 0; t < _countof(Tests); t++)
    {
        sprintf(Args, "%s /FO CSV /FI \"PID eq %s\"", Tests[t].Mode, s_PidText);
        if (!RunTasklist(Args, &Out))
            continue;
        ok(Out.ExitCode == 0, "'%s': exit code %lu\n", Args, Out.ExitCode);
        ok(Out.LineCount >= 2, "'%s': %d lines\n", Args, Out.LineCount);
        if (Out.LineCount >= 2)
        {
            Count = ParseCsv(Out.Lines[0], Fields);
            ok(Count == Tests[t].Fields, "'%s': header has %d fields: '%s'\n", Args, Count, Out.Lines[0]);
            Count = ParseCsv(Out.Lines[1], Fields);
            ok(Count == Tests[t].Fields, "'%s': row has %d fields: '%s'\n", Args, Count, Out.Lines[1]);
            if (Count == Tests[t].Fields)
            {
                ok(!_stricmp(Fields[0], "cmd_apitest.exe"), "'%s': image '%s'\n", Args, Fields[0]);
                ok(!strcmp(Fields[1], s_PidText), "'%s': pid '%s'\n", Args, Fields[1]);
            }
        }
        FreeOutput(&Out);
    }

    // default columns
    sprintf(Args, "/FO CSV /NH /FI \"PID eq %s\"", s_PidText);
    if (RunTasklist(Args, &Out))
    {
        DWORD Session = 0;
        char SessionText[16];

        ProcessIdToSessionId(s_Pid, &Session);
        sprintf(SessionText, "%lu", Session);
        Row = SingleRow(__LINE__, &Out);
        if (Row && ParseCsv(Row, Fields) == 5)
        {
            ok(!strcmp(Fields[3], SessionText), "session '%s', expected %s\n", Fields[3], SessionText);
            ok(isdigit((unsigned char)Fields[4][0]), "mem usage '%s'\n", Fields[4]);
        }
        FreeOutput(&Out);
    }

    // verbose columns
    sprintf(Args, "/V /FO CSV /NH /FI \"PID eq %s\"", s_PidText);
    if (RunTasklist(Args, &Out))
    {
        Row = SingleRow(__LINE__, &Out);
        if (Row && ParseCsv(Row, Fields) == 9)
        {
            ok(!strcmp(Fields[5], "Running") || !strcmp(Fields[5], "Unknown"), "status '%s'\n", Fields[5]);
            ok(strchr(Fields[6], '\\') != NULL, "user name '%s'\n", Fields[6]);
            ok(IsCpuTime(Fields[7]), "cpu time '%s'\n", Fields[7]);
            ok(Fields[8][0] != 0, "window title is empty\n");
        }
        FreeOutput(&Out);
    }

    // services: this process hosts none, some other process does
    if (RunTasklist("/SVC /FO CSV /NH", &Out))
    {
        BOOL Hosted = FALSE, Own = FALSE;
        for (int i = 0; i < Out.LineCount; i++)
        {
            if (ParseCsv(Out.Lines[i], Fields) != 3)
                continue;
            if (!strcmp(Fields[1], s_PidText))
            {
                Own = TRUE;
                ok(!strcmp(Fields[2], "N/A"), "own services '%s'\n", Fields[2]);
            }
            else if (strcmp(Fields[2], "N/A") && Fields[2][0])
            {
                Hosted = TRUE;
            }
        }
        ok(Own, "own process not listed\n");
        ok(Hosted, "no process hosts a service\n");
        FreeOutput(&Out);
    }
}

static void TestList(void)
{
    char Args[128];
    OUTPUT Out;
    int Column = 0;

    sprintf(Args, "/FO LIST /V /FI \"PID eq %s\"", s_PidText);
    if (!RunTasklist(Args, &Out))
        return;
    ok(Out.ExitCode == 0, "exit code %lu\n", Out.ExitCode);
    ok(Out.LineCount >= 10, "%d lines\n", Out.LineCount);
    if (Out.LineCount >= 10)
    {
        const char *Colon = strchr(Out.Lines[2], ':');

        ok(Out.Lines[0][0] == 0, "first line '%s'\n", Out.Lines[0]);
        ok(!strncmp(Out.Lines[2], "PID:", 4) && Colon, "PID line '%s'\n", Out.Lines[2]);
        if (Colon)
        {
            Column = (int)(Colon - Out.Lines[2]) + 1;
            while (Out.Lines[2][Column] == ' ')
                Column++;
        }
        ok(!strcmp(Out.Lines[2] + Column, s_PidText), "PID value '%s'\n", Out.Lines[2] + Column);
        // all values start in the same column
        for (int i = 1; i <= 9; i++)
        {
            int Length = (int)strlen(Out.Lines[i]);
            ok(Length > Column && Out.Lines[i][Column - 1] == ' ' && Out.Lines[i][Column] != ' ',
               "line %d '%s' is not aligned at %d\n", i, Out.Lines[i], Column);
        }
        if (PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_ENGLISH)
        {
            ok(!_stricmp(Out.Lines[1], "Image Name:   cmd_apitest.exe"), "line 1 '%s'\n", Out.Lines[1]);
            ok(!strncmp(Out.Lines[3], "Session Name: ", 14), "line 3 '%s'\n", Out.Lines[3]);
            ok(!strncmp(Out.Lines[9], "Window Title: ", 14), "line 9 '%s'\n", Out.Lines[9]);
        }
    }
    FreeOutput(&Out);

    // one module per line, continuation lines aligned with the value column
    sprintf(Args, "/FO LIST /M /FI \"PID eq %s\"", s_PidText);
    if (Column && RunTasklist(Args, &Out))
    {
        ok(Out.ExitCode == 0, "exit code %lu\n", Out.ExitCode);
        for (int i = 4; i < Out.LineCount; i++)
        {
            if (Out.Lines[i][0])
                ok((int)strspn(Out.Lines[i], " ") == Column, "module line '%s'\n", Out.Lines[i]);
        }
        // the executable itself is not listed, ntdll.dll comes first
        ok(Out.LineCount >= 5 && !_stricmp(Out.Lines[3] + Column, "ntdll.dll"), "first module '%s'\n",
           Out.LineCount >= 4 ? Out.Lines[3] : "");
        FreeOutput(&Out);
    }
}

static void TestModules(void)
{
    static const struct { const char *Pattern; const char *Expected; } Tests[] =
    {
        { "kernel32.dll", "kernel32.dll" },
        { "NTDLL.D*",     "ntdll.dll" },
        { "ntdl?.dll",    "ntdll.dll" },
    };
    char Fields[MAX_FIELDS][512], Args[128];
    const char *Row;
    OUTPUT Out;

    for (int t = 0; t < _countof(Tests); t++)
    {
        sprintf(Args, "/M %s /FO CSV /NH /FI \"PID eq %s\"", Tests[t].Pattern, s_PidText);
        if (!RunTasklist(Args, &Out))
            continue;
        Row = SingleRow(__LINE__, &Out);
        if (Row && ParseCsv(Row, Fields) == 3)
            ok(!_stricmp(Fields[2], Tests[t].Expected), "'%s': modules '%s'\n", Args, Fields[2]);
        FreeOutput(&Out);
    }

    sprintf(Args, "/M nosuchmodule.dll /FO CSV /NH /FI \"PID eq %s\"", s_PidText);
    if (RunTasklist(Args, &Out))
    {
        ok(Out.ExitCode == 0, "exit code %lu\n", Out.ExitCode);
        ok(CountRows(&Out) == 0, "unexpected rows\n");
        FreeOutput(&Out);
    }

    // the token after /M is the module pattern verbatim, even when it
    // names another option; Windows 11 reports no match, not a syntax error
    if (RunTasklist("/M /SVC /FO CSV /NH", &Out))
    {
        ok(Out.ExitCode == 0, "exit code %lu\n", Out.ExitCode);
        ok(CountRows(&Out) == 0, "unexpected rows\n");
        FreeOutput(&Out);
    }
}

static void TestFilters(void)
{
    static const struct { const char *Filter; int Rows; } Tests[] =
    {
        { "MODULES eq kernel32.dll", 1 },
        { "MODULES eq nosuchmodule.dll", 0 },
        { "MODULES ne nosuchmodule.dll", 1 },
        { "CPUTIME ge 0:00:00", 1 },
        { "CPUTIME gt 9999:00:00", 0 },
        { "USERNAME ne nobody\\nobody", 1 },
        { "STATUS ne SUSPENDED", 1 },
        { "STATUS eq NOT RESPONDING", 0 },
        { "SERVICES eq nosuchservice", 0 },
        { "SERVICES ne nosuchservice", 1 },
        { "IMAGENAME eq cmd_apitest.exe", 1 },
        { "IMAGENAME eq cmd_api*", 1 },
        { "IMAGENAME ne cmd_apitest.exe", 0 },
        { "WINDOWTITLE ne nosuchwindowtitle", 1 },
        { "MEMUSAGE gt 0", 1 },
    };
    char Args[256];
    OUTPUT Out;

    for (int t = 0; t < _countof(Tests); t++)
    {
        sprintf(Args, "/FO CSV /NH /FI \"PID eq %s\" /FI \"%s\"", s_PidText, Tests[t].Filter);
        if (!RunTasklist(Args, &Out))
            continue;
        ok(Out.ExitCode == 0, "'%s': exit code %lu\n", Args, Out.ExitCode);
        ok(CountRows(&Out) == Tests[t].Rows, "'%s': %d rows, expected %d\n", Args, CountRows(&Out), Tests[t].Rows);
        FreeOutput(&Out);
    }
}

static void TestSyntax(void)
{
    static const struct { const char *Args; DWORD ExitCode; } Tests[] =
    {
        { "/?", 0 },
        { "/NH /FO LIST", 1 },
        { "/V /SVC", 1 },
        { "/M /V", 0 },
        { "/SVC /M kernel32.dll", 1 },
        { "/FO XML", 1 },
        { "/FO", 1 },
        { "/FO CSV /FO LIST", 1 },
        { "/V /V", 1 },
        { "/FI \"STATUS eq BOGUS\"", 1 },
        { "/FI \"CPUTIME gt 5\"", 1 },
        { "/FI \"CPUTIME gt 1:60:00\"", 1 },
        { "/FI \"IMAGENAME gt x\"", 1 },
        { "/FI \"USERNAME lt x\"", 1 },
        { "/FI \"NOSUCHFIELD eq x\"", 1 },
        { "/ZZ", 1 },
        { "/fo csv /nh /fi \"pid eq 0\"", 0 },
    };
    OUTPUT Out;

    for (int t = 0; t < _countof(Tests); t++)
    {
        if (!RunTasklist(Tests[t].Args, &Out))
            continue;
        ok(Out.ExitCode == Tests[t].ExitCode, "'%s': exit code %lu, expected %lu\n",
           Tests[t].Args, Out.ExitCode, Tests[t].ExitCode);
        FreeOutput(&Out);
    }
}

START_TEST(tasklist)
{
    s_Pid = GetCurrentProcessId();
    sprintf(s_PidText, "%lu", s_Pid);

    TestTableHeaders();
    TestCsv();
    TestList();
    TestModules();
    TestFilters();
    TestSyntax();
}
