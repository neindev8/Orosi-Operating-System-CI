/*
 * PROJECT:     ReactOS Tasklist Command
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Displays a list of currently running processes on the computer.
 * COPYRIGHT:   Copyright 2021 He Yang <1160386205@qq.com>
 *              Copyright 2026 Leeway Open Software
 */

#include "tasklist.h"

// the strings in OptionList are the command-line options.
// should always correspond with the defines below, in sequence (except OPTION_INVALID)
static PCWSTR OptionList[] = { L"?", L"nh", L"fi", L"fo", L"v", L"svc", L"m" };

#define OPTION_INVALID    -1
#define OPTION_HELP       0
#define OPTION_NOHEADER   1
#define OPTION_FILTER     2
#define OPTION_FORMAT     3
#define OPTION_VERBOSE    4
#define OPTION_SERVICES   5
#define OPTION_MODULES    6

typedef enum _OUTPUT_FORMAT
{
    FormatTable,
    FormatList,
    FormatCsv
} OUTPUT_FORMAT;

typedef enum _OUTPUT_MODE
{
    ModeDefault,
    ModeVerbose,
    ModeServices,
    ModeModules
} OUTPUT_MODE;

typedef enum _FILTER_FIELD
{
    FilterImageName,
    FilterPid,
    FilterSession,
    FilterMemUsage,
    FilterStatus,
    FilterSessionName,
    FilterCpuTime,
    FilterUserName,
    FilterServices,
    FilterWindowTitle,
    FilterModules
} FILTER_FIELD;

typedef enum _FILTER_KIND
{
    KindText,
    KindNumber,
    KindTime
} FILTER_KIND;

typedef enum _FILTER_OPERATOR
{
    FilterEqual,
    FilterNotEqual,
    FilterGreater,
    FilterLess,
    FilterGreaterEqual,
    FilterLessEqual
} FILTER_OPERATOR;

typedef struct _TASK_FILTER
{
    FILTER_FIELD Field;
    FILTER_OPERATOR Operator;
    BOOL Prefix;
    ULONGLONG Number;
    WCHAR Text[MAX_PATH];
} TASK_FILTER, *PTASK_FILTER;

typedef enum _COLUMN
{
    ColImageName,
    ColPid,
    ColSessionName,
    ColSession,
    ColMemUsage,
    ColStatus,
    ColUserName,
    ColCpuTime,
    ColWindowTitle,
    ColServices,
    ColModules,
    ColCount
} COLUMN;

static const struct
{
    UINT HeaderId;
    UINT Width;
    BOOL AlignLeft;
} ColumnInfo[ColCount] =
{
    { IDS_HEADER_IMAGENAME,   COLUMNWIDTH_IMAGENAME,   TRUE  },
    { IDS_HEADER_PID,         COLUMNWIDTH_PID,         FALSE },
    { IDS_HEADER_SESSIONNAME, COLUMNWIDTH_SESSIONNAME, TRUE  },
    { IDS_HEADER_SESSION,     COLUMNWIDTH_SESSION,     FALSE },
    { IDS_HEADER_MEMUSAGE,    COLUMNWIDTH_MEMUSAGE,    FALSE },
    { IDS_HEADER_STATUS,      COLUMNWIDTH_STATUS,      TRUE  },
    { IDS_HEADER_USERNAME,    COLUMNWIDTH_USERNAME,    TRUE  },
    { IDS_HEADER_CPUTIME,     COLUMNWIDTH_CPUTIME,     FALSE },
    { IDS_HEADER_WINDOWTITLE, COLUMNWIDTH_WINDOWTITLE, TRUE  },
    { IDS_HEADER_SERVICES,    COLUMNWIDTH_LIST,        TRUE  },
    { IDS_HEADER_MODULES,     COLUMNWIDTH_LIST,        TRUE  },
};

static const COLUMN DefaultColumns[] = { ColImageName, ColPid, ColSessionName, ColSession, ColMemUsage };
static const COLUMN VerboseColumns[] = { ColImageName, ColPid, ColSessionName, ColSession, ColMemUsage,
                                         ColStatus, ColUserName, ColCpuTime, ColWindowTitle };
static const COLUMN ServiceColumns[] = { ColImageName, ColPid, ColServices };
static const COLUMN ModuleColumns[]  = { ColImageName, ColPid, ColModules };

// A list of zero-terminated strings stored back to back
typedef struct _STRING_LIST
{
    PWSTR Buffer;
    SIZE_T Length;
    SIZE_T Capacity;
    UINT Count;
} STRING_LIST, *PSTRING_LIST;

typedef struct _TASK_INFO
{
    PSYSTEM_PROCESS_INFORMATION Spi;
    PCWSTR ImageName;
    DWORD Pid;
    BOOL UserDone;
    WCHAR UserName[2 * 256 + 2];
    BOOL WindowDone;
    HWND Window;
    WCHAR WindowTitle[256];
    BOOL ModulesDone;
    BOOL ModulesOk;
    STRING_LIST Modules;
    BOOL ServicesDone;
    STRING_LIST Services;
} TASK_INFO, *PTASK_INFO;

typedef struct _TASKLIST_OPTIONS
{
    OUTPUT_FORMAT Format;
    OUTPUT_MODE Mode;
    BOOL NoHeader;
    PCWSTR ModulePattern;
    PTASK_FILTER Filters;
    UINT FilterCount;
} TASKLIST_OPTIONS, *PTASKLIST_OPTIONS;

typedef struct _WINDOW_ENTRY
{
    HWND Window;
    DWORD Pid;
} WINDOW_ENTRY;

typedef struct _SESSION_NAME
{
    ULONG SessionId;
    WCHAR Name[64];
} SESSION_NAME;

static WINDOW_ENTRY *WindowList;
static UINT WindowCount, WindowCapacity;
static BOOL WindowsLoaded;

static LPENUM_SERVICE_STATUS_PROCESSW ServiceList;
static DWORD ServiceCount;
static BOOL ServicesLoaded;

static SESSION_NAME SessionNames[16];
static UINT SessionNameCount;

static WCHAR NotAvailable[RES_STR_MAXLEN];

static BOOL StringListAdd(PSTRING_LIST List, PCWSTR String)
{
    SIZE_T Needed = wcslen(String) + 1;

    if (List->Length + Needed > List->Capacity)
    {
        SIZE_T NewCapacity = max(List->Capacity * 2, List->Length + Needed + 256);
        PWSTR NewBuffer = List->Buffer ? HeapReAlloc(GetProcessHeap(), 0, List->Buffer, NewCapacity * sizeof(WCHAR))
                                       : HeapAlloc(GetProcessHeap(), 0, NewCapacity * sizeof(WCHAR));
        if (!NewBuffer)
            return FALSE;
        List->Buffer = NewBuffer;
        List->Capacity = NewCapacity;
    }
    RtlCopyMemory(List->Buffer + List->Length, String, Needed * sizeof(WCHAR));
    List->Length += Needed;
    List->Count++;
    return TRUE;
}

static VOID StringListFree(PSTRING_LIST List)
{
    if (List->Buffer)
        HeapFree(GetProcessHeap(), 0, List->Buffer);
    RtlZeroMemory(List, sizeof(*List));
}

static PCWSTR StringListNext(PCWSTR String)
{
    return String + wcslen(String) + 1;
}

// Case-insensitive match with '*' and '?' wildcards
static BOOL WildcardMatch(PCWSTR Pattern, PCWSTR String)
{
    while (*Pattern)
    {
        if (*Pattern == L'*')
        {
            while (*Pattern == L'*')
                Pattern++;
            if (!*Pattern)
                return TRUE;
            for (; *String; String++)
            {
                if (WildcardMatch(Pattern, String))
                    return TRUE;
            }
            return FALSE;
        }
        if (!*String)
            return FALSE;
        if (*Pattern != L'?' && towupper(*Pattern) != towupper(*String))
            return FALSE;
        Pattern++;
        String++;
    }
    return !*String;
}

static VOID LoadResString(UINT uID, PWSTR Buffer, UINT BufferLength)
{
    if (!LoadStringW(NULL, uID, Buffer, BufferLength))
        Buffer[0] = UNICODE_NULL;
}

// Print split line
VOID PrintSplitLine(UINT Length)
{
    for (; Length; Length--)
    {
        ConPuts(StdOut, L"=");
    }
}

// Print spaces
VOID PrintSpace(UINT Length)
{
    ConPrintf(StdOut, L"%*ls", (INT)Length, L"");
}

// Print a string.
// if bAlignLeft == TRUE then aligned to left, otherwise aligned to right
// MaxWidth is the width for printing.
VOID PrintString(LPCWSTR String, UINT MaxWidth, BOOL bAlignLeft)
{
    ConPrintf(StdOut, bAlignLeft ? L"%-*.*ls" : L"%*.*ls", MaxWidth, MaxWidth, String);
}

// Format memory size using KB as unit, with comma-separated number
static VOID FormatMemory(SIZE_T MemorySizeByte, PWSTR Buffer, SIZE_T BufferLength)
{
    SIZE_T MemorySize = MemorySizeByte >> 10;

    WCHAR NumberString[27] = { 0 }; // length 26 is enough to display ULLONG_MAX in decimal with comma, one more for zero-terminated.
    C_ASSERT(sizeof(SIZE_T) <= 8);

    PWCHAR pNumberStr = NumberString;

    // calculate the length
    UINT PrintLength = 0;
    SIZE_T Tmp = MemorySize;
    SIZE_T Mod = 1;

    do
    {
        Tmp /= 10;
        PrintLength++;
        Mod *= 10;
    } while (Tmp);

    for (UINT i = PrintLength; i; i--)
    {
        Mod /= 10;
        *pNumberStr = L'0' + (WCHAR)(MemorySize / Mod);
        MemorySize %= Mod;
        pNumberStr++;

        if (i != 1 && i % 3 == 1)
        {
            *pNumberStr = L',';
            pNumberStr++;
        }
    }

    WCHAR FormatStr[RES_STR_MAXLEN];
    LoadResString(IDS_MEMORY_STR, FormatStr, _countof(FormatStr));
    StringCchPrintfW(Buffer, BufferLength, FormatStr, NumberString);
}

static ULONGLONG GetCpuSeconds(PSYSTEM_PROCESS_INFORMATION pSPI)
{
    return (ULONGLONG)(pSPI->KernelTime.QuadPart + pSPI->UserTime.QuadPart) / 10000000;
}

static BOOL CALLBACK CollectWindow(HWND hWnd, LPARAM lParam)
{
    DWORD Pid = 0;

    UNREFERENCED_PARAMETER(lParam);

    if (WindowCount == WindowCapacity)
    {
        UINT NewCapacity = max(WindowCapacity * 2, 256);
        WINDOW_ENTRY *NewList = WindowList ? HeapReAlloc(GetProcessHeap(), 0, WindowList, NewCapacity * sizeof(*NewList))
                                           : HeapAlloc(GetProcessHeap(), 0, NewCapacity * sizeof(*NewList));
        if (!NewList)
            return FALSE;
        WindowList = NewList;
        WindowCapacity = NewCapacity;
    }
    GetWindowThreadProcessId(hWnd, &Pid);
    WindowList[WindowCount].Window = hWnd;
    WindowList[WindowCount].Pid = Pid;
    WindowCount++;
    return TRUE;
}

static VOID LoadWindows(VOID)
{
    if (WindowsLoaded)
        return;
    WindowsLoaded = TRUE;
    EnumWindows(CollectWindow, 0);
}

static VOID LoadServices(VOID)
{
    SC_HANDLE hScm;
    PBYTE Buffer = NULL;
    DWORD BufferSize = 0, Needed = 0, Count = 0, Resume;

    if (ServicesLoaded)
        return;
    ServicesLoaded = TRUE;

    hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE);
    if (!hScm)
        return;

    for (UINT Retry = 0; Retry < NT_SYSTEM_QUERY_MAX_RETRY; Retry++)
    {
        Resume = 0;
        if (EnumServicesStatusExW(hScm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_ACTIVE,
                                  Buffer, BufferSize, &Needed, &Count, &Resume, NULL))
        {
            ServiceList = (LPENUM_SERVICE_STATUS_PROCESSW)Buffer;
            ServiceCount = Count;
            Buffer = NULL;
            break;
        }
        if (GetLastError() != ERROR_MORE_DATA)
            break;

        if (Buffer)
            HeapFree(GetProcessHeap(), 0, Buffer);
        BufferSize = Needed + 4096;
        Buffer = HeapAlloc(GetProcessHeap(), 0, BufferSize);
        if (!Buffer)
            break;
    }

    if (Buffer)
        HeapFree(GetProcessHeap(), 0, Buffer);
    CloseServiceHandle(hScm);
}

static PCWSTR GetSessionName(ULONG SessionId)
{
    PWSTR Name = NULL;
    DWORD Size = 0;
    UINT i;

    for (i = 0; i < SessionNameCount; i++)
    {
        if (SessionNames[i].SessionId == SessionId)
            return SessionNames[i].Name;
    }

    if (SessionNameCount == _countof(SessionNames))
        i = _countof(SessionNames) - 1;
    else
        i = SessionNameCount++;

    SessionNames[i].SessionId = SessionId;
    SessionNames[i].Name[0] = UNICODE_NULL;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, SessionId, WTSWinStationName, &Name, &Size) && Name)
    {
        StringCchCopyW(SessionNames[i].Name, _countof(SessionNames[i].Name), Name);
        WTSFreeMemory(Name);
    }
    return SessionNames[i].Name;
}

static BOOL FormatAccount(PSID Sid, PWSTR Buffer, SIZE_T BufferLength)
{
    WCHAR Name[256], Domain[256];
    DWORD NameLength = _countof(Name), DomainLength = _countof(Domain);
    SID_NAME_USE Use;

    if (!LookupAccountSidW(NULL, Sid, Name, &NameLength, Domain, &DomainLength, &Use))
        return FALSE;
    if (Domain[0])
        StringCchPrintfW(Buffer, BufferLength, L"%s\\%s", Domain, Name);
    else
        StringCchCopyW(Buffer, BufferLength, Name);
    return TRUE;
}

static PCWSTR GetTaskUserName(PTASK_INFO Task)
{
    HANDLE hProcess, hToken;
    BYTE TokenBuffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD Length;

    if (Task->UserDone)
        return Task->UserName[0] ? Task->UserName : NotAvailable;
    Task->UserDone = TRUE;
    Task->UserName[0] = UNICODE_NULL;

    if (!Task->Pid)
    {
        BYTE SidBuffer[SECURITY_MAX_SID_SIZE];
        DWORD SidSize = sizeof(SidBuffer);

        if (CreateWellKnownSid(WinLocalSystemSid, NULL, SidBuffer, &SidSize))
            FormatAccount(SidBuffer, Task->UserName, _countof(Task->UserName));
        return Task->UserName[0] ? Task->UserName : NotAvailable;
    }

    hProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Task->Pid);
    if (!hProcess)
        hProcess = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, Task->Pid);
    if (!hProcess)
        return NotAvailable;

    if (OpenProcessToken(hProcess, TOKEN_QUERY, &hToken))
    {
        if (GetTokenInformation(hToken, TokenUser, TokenBuffer, sizeof(TokenBuffer), &Length))
            FormatAccount(((PTOKEN_USER)TokenBuffer)->User.Sid, Task->UserName, _countof(Task->UserName));
        CloseHandle(hToken);
    }
    CloseHandle(hProcess);
    return Task->UserName[0] ? Task->UserName : NotAvailable;
}

static VOID LoadWindow(PTASK_INFO Task)
{
    if (Task->WindowDone)
        return;
    Task->WindowDone = TRUE;
    Task->Window = NULL;
    Task->WindowTitle[0] = UNICODE_NULL;

    LoadWindows();
    for (UINT i = 0; i < WindowCount; i++)
    {
        if (WindowList[i].Pid == Task->Pid)
        {
            Task->Window = WindowList[i].Window;
            if (!GetWindowTextW(Task->Window, Task->WindowTitle, _countof(Task->WindowTitle)))
                Task->WindowTitle[0] = UNICODE_NULL;
            break;
        }
    }
}

static PCWSTR GetWindowTitle(PTASK_INFO Task)
{
    LoadWindow(Task);
    return Task->WindowTitle[0] ? Task->WindowTitle : NotAvailable;
}

static BOOL IsSuspended(PSYSTEM_PROCESS_INFORMATION pSPI)
{
    PSYSTEM_THREAD_INFORMATION Threads = (PSYSTEM_THREAD_INFORMATION)(pSPI + 1);

    if (!pSPI->NumberOfThreads || !pSPI->UniqueProcessId)
        return FALSE;
    for (ULONG i = 0; i < pSPI->NumberOfThreads; i++)
    {
        if (Threads[i].ThreadState != Waiting || Threads[i].WaitReason != Suspended)
            return FALSE;
    }
    return TRUE;
}

static PCWSTR GetStatus(PTASK_INFO Task)
{
    if (IsSuspended(Task->Spi))
        return L"Suspended";
    LoadWindow(Task);
    if (!Task->Window)
        return L"Unknown";
    return IsHungAppWindow(Task->Window) ? L"Not Responding" : L"Running";
}

static VOID LoadModules(PTASK_INFO Task)
{
    HANDLE hProcess;
    HMODULE *Modules = NULL;
    DWORD Needed = 0, Size = 0;
    WCHAR Name[MAX_PATH];

    if (Task->ModulesDone)
        return;
    Task->ModulesDone = TRUE;
    if (!Task->Pid)
        return;

    hProcess = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, Task->Pid);
    if (!hProcess)
        return;

    for (UINT Retry = 0; Retry < NT_SYSTEM_QUERY_MAX_RETRY; Retry++)
    {
        if (!EnumProcessModulesEx(hProcess, Modules, Size, &Needed, LIST_MODULES_ALL))
            break;
        if (Needed <= Size)
        {
            Task->ModulesOk = TRUE;
            break;
        }
        if (Modules)
            HeapFree(GetProcessHeap(), 0, Modules);
        Size = Needed + 16 * sizeof(HMODULE);
        Modules = HeapAlloc(GetProcessHeap(), 0, Size);
        if (!Modules)
            break;
    }

    if (Task->ModulesOk)
    {
        // The first module is the executable itself
        for (DWORD i = 1; i < Needed / sizeof(HMODULE); i++)
        {
            if (GetModuleBaseNameW(hProcess, Modules[i], Name, _countof(Name)))
                StringListAdd(&Task->Modules, Name);
        }
    }

    if (Modules)
        HeapFree(GetProcessHeap(), 0, Modules);
    CloseHandle(hProcess);
}

static VOID LoadTaskServices(PTASK_INFO Task)
{
    if (Task->ServicesDone)
        return;
    Task->ServicesDone = TRUE;
    if (!Task->Pid)
        return;

    LoadServices();
    for (DWORD i = 0; i < ServiceCount; i++)
    {
        if (ServiceList[i].ServiceStatusProcess.dwProcessId == Task->Pid)
            StringListAdd(&Task->Services, ServiceList[i].lpServiceName);
    }
}

static BOOL MatchText(PCWSTR Value, PTASK_FILTER Filter)
{
    BOOL Match = Filter->Prefix ? !_wcsnicmp(Value, Filter->Text, wcslen(Filter->Text))
                                : !_wcsicmp(Value, Filter->Text);
    return (Filter->Operator == FilterNotEqual) ? !Match : Match;
}

static BOOL MatchList(PSTRING_LIST List, PTASK_FILTER Filter)
{
    BOOL Found = FALSE;
    PCWSTR String = List->Buffer;

    for (UINT i = 0; i < List->Count && !Found; i++, String = StringListNext(String))
    {
        Found = Filter->Prefix ? !_wcsnicmp(String, Filter->Text, wcslen(Filter->Text))
                               : !_wcsicmp(String, Filter->Text);
    }
    return (Filter->Operator == FilterNotEqual) ? !Found : Found;
}

static BOOL MatchUserName(PTASK_INFO Task, PTASK_FILTER Filter)
{
    PCWSTR UserName = GetTaskUserName(Task);
    PCWSTR Separator;

    // Without a domain in the filter, only the user part is compared
    if (!wcschr(Filter->Text, L'\\') && (Separator = wcschr(UserName, L'\\')) != NULL)
        UserName = Separator + 1;
    return MatchText(UserName, Filter);
}

static BOOL CompareNumber(ULONGLONG Value, PTASK_FILTER Filter)
{
    switch (Filter->Operator)
    {
        case FilterEqual:        return Value == Filter->Number;
        case FilterNotEqual:     return Value != Filter->Number;
        case FilterGreater:      return Value > Filter->Number;
        case FilterLess:         return Value < Filter->Number;
        case FilterGreaterEqual: return Value >= Filter->Number;
        case FilterLessEqual:    return Value <= Filter->Number;
    }
    return FALSE;
}

static BOOL MatchFilters(PTASK_INFO Task, PTASK_FILTER Filters, UINT FilterCount)
{
    PSYSTEM_PROCESS_INFORMATION pSPI = Task->Spi;

    for (UINT i = 0; i < FilterCount; i++)
    {
        PTASK_FILTER Filter = &Filters[i];
        BOOL Match;

        switch (Filter->Field)
        {
            case FilterImageName:
                Match = MatchText(Task->ImageName, Filter);
                break;
            case FilterPid:
                Match = CompareNumber(Task->Pid, Filter);
                break;
            case FilterSession:
                Match = CompareNumber(pSPI->SessionId, Filter);
                break;
            case FilterMemUsage:
                Match = CompareNumber(pSPI->WorkingSetSize >> 10, Filter);
                break;
            case FilterCpuTime:
                Match = CompareNumber(GetCpuSeconds(pSPI), Filter);
                break;
            case FilterStatus:
                Match = MatchText(GetStatus(Task), Filter);
                break;
            case FilterSessionName:
                Match = MatchText(GetSessionName(pSPI->SessionId), Filter);
                break;
            case FilterUserName:
                Match = MatchUserName(Task, Filter);
                break;
            case FilterWindowTitle:
                Match = MatchText(GetWindowTitle(Task), Filter);
                break;
            case FilterServices:
                LoadTaskServices(Task);
                Match = MatchList(&Task->Services, Filter);
                break;
            case FilterModules:
                LoadModules(Task);
                Match = MatchList(&Task->Modules, Filter);
                break;
            default:
                Match = FALSE;
                break;
        }
        if (!Match)
            return FALSE;
    }
    return TRUE;
}

static LPCWSTR SkipSpaces(LPCWSTR String)
{
    while (*String == L' ' || *String == L'\t')
        String++;
    return String;
}

static LPCWSTR TakeToken(LPCWSTR String, LPWSTR Token, SIZE_T TokenLength)
{
    SIZE_T Length = 0;

    String = SkipSpaces(String);
    while (*String && *String != L' ' && *String != L'\t')
    {
        if (Length + 1 >= TokenLength)
            return NULL;
        Token[Length++] = *String++;
    }
    Token[Length] = UNICODE_NULL;
    return Length ? String : NULL;
}

static BOOL ParseNumber(LPCWSTR *String, ULONGLONG *Number)
{
    LPCWSTR p = *String;

    if (*p < L'0' || *p > L'9')
        return FALSE;
    *Number = 0;
    for (; *p >= L'0' && *p <= L'9'; p++)
    {
        if (*Number > (MAXULONGLONG - 9) / 10)
            return FALSE;
        *Number = *Number * 10 + (*p - L'0');
    }
    *String = p;
    return TRUE;
}

// hh:mm:ss
static BOOL ParseTime(LPCWSTR String, ULONGLONG *Seconds)
{
    ULONGLONG Hours, Minutes, Secs;

    if (!ParseNumber(&String, &Hours) || *String++ != L':')
        return FALSE;
    if (!ParseNumber(&String, &Minutes) || *String++ != L':' || Minutes > 59)
        return FALSE;
    if (!ParseNumber(&String, &Secs) || *String || Secs > 59)
        return FALSE;
    if (Hours > (MAXULONGLONG - 3599) / 3600)
        return FALSE;
    *Seconds = Hours * 3600 + Minutes * 60 + Secs;
    return TRUE;
}

static BOOL ParseFilter(LPCWSTR String, PTASK_FILTER Filter)
{
    static const struct { LPCWSTR Name; FILTER_FIELD Field; FILTER_KIND Kind; } Fields[] =
    {
        { L"STATUS", FilterStatus, KindText },
        { L"IMAGENAME", FilterImageName, KindText },
        { L"PID", FilterPid, KindNumber },
        { L"SESSION", FilterSession, KindNumber },
        { L"SESSIONNAME", FilterSessionName, KindText },
        { L"CPUTIME", FilterCpuTime, KindTime },
        { L"MEMUSAGE", FilterMemUsage, KindNumber },
        { L"USERNAME", FilterUserName, KindText },
        { L"SERVICES", FilterServices, KindText },
        { L"WINDOWTITLE", FilterWindowTitle, KindText },
        { L"MODULES", FilterModules, KindText },
    };
    static const struct { LPCWSTR Name; FILTER_OPERATOR Operator; } Operators[] =
    {
        { L"eq", FilterEqual },
        { L"ne", FilterNotEqual },
        { L"gt", FilterGreater },
        { L"lt", FilterLess },
        { L"ge", FilterGreaterEqual },
        { L"le", FilterLessEqual },
    };
    static const LPCWSTR StatusValues[] = { L"RUNNING", L"SUSPENDED", L"NOT RESPONDING", L"UNKNOWN" };
    WCHAR Name[32], Operator[8];
    SIZE_T Length, i;
    FILTER_KIND Kind = KindText;
    BOOL Found = FALSE;

    String = TakeToken(String, Name, _countof(Name));
    if (!String)
        return FALSE;
    String = TakeToken(String, Operator, _countof(Operator));
    if (!String)
        return FALSE;

    for (i = 0; i < _countof(Fields); i++)
    {
        if (!_wcsicmp(Name, Fields[i].Name))
        {
            Filter->Field = Fields[i].Field;
            Kind = Fields[i].Kind;
            Found = TRUE;
            break;
        }
    }
    if (!Found)
        return FALSE;

    Found = FALSE;
    for (i = 0; i < _countof(Operators); i++)
    {
        if (!_wcsicmp(Operator, Operators[i].Name))
        {
            Filter->Operator = Operators[i].Operator;
            Found = TRUE;
            break;
        }
    }
    if (!Found)
        return FALSE;
    if (Kind == KindText && Filter->Operator != FilterEqual && Filter->Operator != FilterNotEqual)
        return FALSE;

    String = SkipSpaces(String);
    Length = wcslen(String);
    while (Length && (String[Length - 1] == L' ' || String[Length - 1] == L'\t'))
        Length--;
    if (!Length || Length >= _countof(Filter->Text))
        return FALSE;
    RtlCopyMemory(Filter->Text, String, Length * sizeof(WCHAR));
    Filter->Text[Length] = UNICODE_NULL;
    Filter->Prefix = FALSE;

    if (Kind == KindNumber)
    {
        LPCWSTR p = Filter->Text;
        return ParseNumber(&p, &Filter->Number) && !*p;
    }
    if (Kind == KindTime)
        return ParseTime(Filter->Text, &Filter->Number);

    if (Filter->Field == FilterStatus)
    {
        for (i = 0; i < _countof(StatusValues); i++)
        {
            if (!_wcsicmp(Filter->Text, StatusValues[i]))
                return TRUE;
        }
        return FALSE;
    }

    Filter->Prefix = (Filter->Text[Length - 1] == L'*');
    if (Filter->Prefix)
        Filter->Text[Length - 1] = UNICODE_NULL;
    if (wcschr(Filter->Text, L'*'))
        return FALSE;
    return TRUE;
}

// Value of a single-valued column
static PCWSTR GetColumnText(PTASK_INFO Task, COLUMN Column, PWSTR Buffer, SIZE_T BufferLength)
{
    PSYSTEM_PROCESS_INFORMATION pSPI = Task->Spi;
    ULONGLONG Seconds;

    switch (Column)
    {
        case ColImageName:
            return Task->ImageName;
        case ColPid:
            StringCchPrintfW(Buffer, BufferLength, L"%lu", Task->Pid);
            return Buffer;
        case ColSessionName:
            return GetSessionName(pSPI->SessionId);
        case ColSession:
            StringCchPrintfW(Buffer, BufferLength, L"%lu", pSPI->SessionId);
            return Buffer;
        case ColMemUsage:
            FormatMemory(pSPI->WorkingSetSize, Buffer, BufferLength);
            return Buffer;
        case ColStatus:
            return GetStatus(Task);
        case ColUserName:
            return GetTaskUserName(Task);
        case ColCpuTime:
            Seconds = GetCpuSeconds(pSPI);
            StringCchPrintfW(Buffer, BufferLength, L"%I64u:%02u:%02u",
                             Seconds / 3600, (UINT)(Seconds / 60 % 60), (UINT)(Seconds % 60));
            return Buffer;
        case ColWindowTitle:
            return GetWindowTitle(Task);
        default:
            return L"";
    }
}

// Value of a multi-valued column, or NULL when it is not available
static PSTRING_LIST GetColumnList(PTASK_INFO Task, COLUMN Column)
{
    if (Column == ColServices)
    {
        LoadTaskServices(Task);
        return Task->Services.Count ? &Task->Services : NULL;
    }
    LoadModules(Task);
    return Task->Modules.Count ? &Task->Modules : NULL;
}

static VOID PrintCsvField(PCWSTR String)
{
    ConPuts(StdOut, L"\"");
    for (; *String; String++)
    {
        if (*String == L'"')
            ConPuts(StdOut, L"\"\"");
        else
            ConPrintf(StdOut, L"%lc", *String);
    }
    ConPuts(StdOut, L"\"");
}

static VOID PrintTableListLine(PCWSTR Line, UINT Width, UINT Indent, PBOOL FirstLine)
{
    if (!*FirstLine)
    {
        ConPuts(StdOut, L"\n");
        PrintSpace(Indent);
    }
    PrintString(Line, Width, TRUE);
    *FirstLine = FALSE;
}

static VOID PrintTableList(PSTRING_LIST List, UINT Width, UINT Indent)
{
    WCHAR Line[COLUMNWIDTH_LIST + 1], Token[MAX_PATH + 2];
    SIZE_T LineLength = 0, TokenLength;
    BOOL FirstLine = TRUE;
    PCWSTR Item;
    UINT i;

    if (!List)
    {
        PrintString(NotAvailable, Width, TRUE);
        return;
    }

    // Items are separated by ", " and wrapped at the column width
    Line[0] = UNICODE_NULL;
    for (i = 0, Item = List->Buffer; i < List->Count; i++, Item = StringListNext(Item))
    {
        StringCchPrintfW(Token, _countof(Token), (i + 1 < List->Count) ? L"%s," : L"%s", Item);
        TokenLength = wcslen(Token);

        if (LineLength && LineLength + 1 + TokenLength > Width)
        {
            PrintTableListLine(Line, Width, Indent, &FirstLine);
            Line[0] = UNICODE_NULL;
            LineLength = 0;
        }
        if (LineLength)
            StringCchCatW(Line, _countof(Line), L" ");
        StringCchCatW(Line, _countof(Line), Token);
        LineLength = wcslen(Line);
    }
    PrintTableListLine(Line, Width, Indent, &FirstLine);
}

static VOID PrintTableHeader(const COLUMN *Columns, UINT ColumnCount)
{
    WCHAR Header[RES_STR_MAXLEN];
    UINT i;

    for (i = 0; i < ColumnCount; i++)
    {
        if (i)
            PrintSpace(1);
        LoadResString(ColumnInfo[Columns[i]].HeaderId, Header, _countof(Header));
        PrintString(Header, ColumnInfo[Columns[i]].Width, ColumnInfo[Columns[i]].AlignLeft);
    }
    ConPuts(StdOut, L"\n");

    for (i = 0; i < ColumnCount; i++)
    {
        if (i)
            PrintSpace(1);
        PrintSplitLine(ColumnInfo[Columns[i]].Width);
    }
    ConPuts(StdOut, L"\n");
}

static VOID PrintCsvHeader(const COLUMN *Columns, UINT ColumnCount)
{
    WCHAR Header[RES_STR_MAXLEN];

    for (UINT i = 0; i < ColumnCount; i++)
    {
        if (i)
            ConPuts(StdOut, L",");
        LoadResString(ColumnInfo[Columns[i]].HeaderId, Header, _countof(Header));
        PrintCsvField(Header);
    }
    ConPuts(StdOut, L"\n");
}

// The value column of the list format, shared by every mode
static UINT GetListLabelWidth(VOID)
{
    WCHAR Header[RES_STR_MAXLEN];
    UINT Width = 0;

    for (UINT i = 0; i < ColCount; i++)
    {
        LoadResString(ColumnInfo[i].HeaderId, Header, _countof(Header));
        Width = max(Width, (UINT)wcslen(Header) + 2);
    }
    return Width;
}

static VOID PrintTask(PTASKLIST_OPTIONS Options, PTASK_INFO Task, const COLUMN *Columns, UINT ColumnCount, UINT LabelWidth)
{
    WCHAR Buffer[64], Header[RES_STR_MAXLEN + 1];
    UINT i;

    if (Options->Format == FormatList)
        ConPuts(StdOut, L"\n");

    for (i = 0; i < ColumnCount; i++)
    {
        COLUMN Column = Columns[i];
        BOOL IsList = (Column == ColServices || Column == ColModules);
        PSTRING_LIST List = IsList ? GetColumnList(Task, Column) : NULL;
        PCWSTR Text = IsList ? NULL : GetColumnText(Task, Column, Buffer, _countof(Buffer));
        PCWSTR Item;
        UINT j;

        switch (Options->Format)
        {
            case FormatTable:
                if (i)
                    PrintSpace(1);
                if (IsList)
                    PrintTableList(List, ColumnInfo[Column].Width,
                                   COLUMNWIDTH_IMAGENAME + 1 + COLUMNWIDTH_PID + 1);
                else
                    PrintString(Text, ColumnInfo[Column].Width, ColumnInfo[Column].AlignLeft);
                break;

            case FormatList:
                LoadResString(ColumnInfo[Column].HeaderId, Header, _countof(Header) - 1);
                StringCchCatW(Header, _countof(Header), L":");
                ConPrintf(StdOut, L"%-*ls", (INT)LabelWidth, Header);
                if (!IsList)
                {
                    ConPrintf(StdOut, L"%ls\n", Text);
                }
                else if (!List)
                {
                    ConPrintf(StdOut, L"%ls\n", NotAvailable);
                }
                else
                {
                    for (j = 0, Item = List->Buffer; j < List->Count; j++, Item = StringListNext(Item))
                    {
                        if (j)
                            PrintSpace(LabelWidth);
                        ConPrintf(StdOut, L"%ls\n", Item);
                    }
                }
                break;

            case FormatCsv:
                if (i)
                    ConPuts(StdOut, L",");
                if (!IsList)
                {
                    PrintCsvField(Text);
                }
                else if (!List)
                {
                    PrintCsvField(NotAvailable);
                }
                else
                {
                    // Items are joined with "," inside one field
                    ConPuts(StdOut, L"\"");
                    for (j = 0, Item = List->Buffer; j < List->Count; j++, Item = StringListNext(Item))
                    {
                        PCWSTR ch;

                        if (j)
                            ConPuts(StdOut, L",");
                        for (ch = Item; *ch; ch++)
                        {
                            if (*ch == L'"')
                                ConPuts(StdOut, L"\"\"");
                            else
                                ConPrintf(StdOut, L"%lc", *ch);
                        }
                    }
                    ConPuts(StdOut, L"\"");
                }
                break;
        }
    }

    if (Options->Format != FormatList)
        ConPuts(StdOut, L"\n");
}

// Keep only the modules that match the /M pattern
static BOOL FilterModulePattern(PTASK_INFO Task, PCWSTR Pattern)
{
    STRING_LIST Matched = { 0 };
    PCWSTR Item;
    UINT i;

    LoadModules(Task);
    for (i = 0, Item = Task->Modules.Buffer; i < Task->Modules.Count; i++, Item = StringListNext(Item))
    {
        if (WildcardMatch(Pattern, Item))
            StringListAdd(&Matched, Item);
    }
    StringListFree(&Task->Modules);
    Task->Modules = Matched;
    return Matched.Count != 0;
}

static PSYSTEM_PROCESS_INFORMATION QueryProcesses(VOID)
{
    // Call NtQuerySystemInformation for the process information
    ULONG ProcessInfoBufferLength = 0;
    ULONG ResultLength = 0;
    PBYTE ProcessInfoBuffer = NULL;

    // Get the buffer size we need
    NTSTATUS Status = NtQuerySystemInformation(SystemProcessInformation, NULL, 0, &ResultLength);

    // New process/thread might appear before we call for the actual data.
    // Try to avoid this by retrying several times.
    for (UINT Retry = 0; Retry < NT_SYSTEM_QUERY_MAX_RETRY; Retry++)
    {
        // (Re)allocate buffer
        ProcessInfoBufferLength = ResultLength;
        ResultLength = 0;
        if (ProcessInfoBuffer)
        {
            PBYTE NewProcessInfoBuffer = HeapReAlloc(GetProcessHeap(), 0,
                                                     ProcessInfoBuffer,
                                                     ProcessInfoBufferLength);
            if (NewProcessInfoBuffer)
            {
                ProcessInfoBuffer = NewProcessInfoBuffer;
            }
            else
            {
                // out of memory
                ConResMsgPrintf(StdErr, 0, IDS_OUT_OF_MEMORY);
                HeapFree(GetProcessHeap(), 0, ProcessInfoBuffer);
                return NULL;
            }
        }
        else
        {
            ProcessInfoBuffer = HeapAlloc(GetProcessHeap(), 0, ProcessInfoBufferLength);
            if (!ProcessInfoBuffer)
            {
                // out of memory
                ConResMsgPrintf(StdErr, 0, IDS_OUT_OF_MEMORY);
                return NULL;
            }
        }

        // Query information
        Status = NtQuerySystemInformation(SystemProcessInformation,
                                          ProcessInfoBuffer,
                                          ProcessInfoBufferLength,
                                          &ResultLength);
        if (Status != STATUS_INFO_LENGTH_MISMATCH)
        {
            break;
        }
    }

    if (!NT_SUCCESS(Status))
    {
        // tried NT_SYSTEM_QUERY_MAX_RETRY times, or failed with some other reason
        ConResMsgPrintf(StdErr, 0, IDS_ENUM_FAILED);
        HeapFree(GetProcessHeap(), 0, ProcessInfoBuffer);
        return NULL;
    }
    return (PSYSTEM_PROCESS_INFORMATION)ProcessInfoBuffer;
}

BOOL EnumProcessAndPrint(PTASKLIST_OPTIONS Options)
{
    const COLUMN *Columns;
    UINT ColumnCount, LabelWidth = 0;
    PSYSTEM_PROCESS_INFORMATION ProcessInfo, pSPI;
    BOOL bPrinted = FALSE;

    switch (Options->Mode)
    {
        case ModeVerbose:  Columns = VerboseColumns; ColumnCount = _countof(VerboseColumns); break;
        case ModeServices: Columns = ServiceColumns; ColumnCount = _countof(ServiceColumns); break;
        case ModeModules:  Columns = ModuleColumns;  ColumnCount = _countof(ModuleColumns);  break;
        default:           Columns = DefaultColumns; ColumnCount = _countof(DefaultColumns); break;
    }

    LoadResString(IDS_NOT_AVAILABLE, NotAvailable, _countof(NotAvailable));
    if (Options->Format == FormatList)
        LabelWidth = GetListLabelWidth();

    ProcessInfo = QueryProcesses();
    if (!ProcessInfo)
        return FALSE;

    for (pSPI = ProcessInfo; pSPI; )
    {
        TASK_INFO Task;
        BOOL Show;

        RtlZeroMemory(&Task, sizeof(Task));
        Task.Spi = pSPI;
        Task.Pid = (DWORD)(ULONG_PTR)pSPI->UniqueProcessId;
        Task.ImageName = pSPI->UniqueProcessId ? pSPI->ImageName.Buffer : L"System Idle Process";
        if (!Task.ImageName)
            Task.ImageName = L"";

        Show = MatchFilters(&Task, Options->Filters, Options->FilterCount);
        if (Show && Options->Mode == ModeModules && Options->ModulePattern)
            Show = FilterModulePattern(&Task, Options->ModulePattern);

        if (Show)
        {
            if (!bPrinted)
            {
                if (Options->Format == FormatTable)
                {
                    ConPuts(StdOut, L"\n");
                    if (!Options->NoHeader)
                        PrintTableHeader(Columns, ColumnCount);
                }
                else if (Options->Format == FormatCsv && !Options->NoHeader)
                {
                    PrintCsvHeader(Columns, ColumnCount);
                }
                bPrinted = TRUE;
            }
            PrintTask(Options, &Task, Columns, ColumnCount, LabelWidth);
        }

        StringListFree(&Task.Modules);
        StringListFree(&Task.Services);

        if (pSPI->NextEntryOffset == 0)
            break;
        pSPI = (PSYSTEM_PROCESS_INFORMATION)((LPBYTE)pSPI + pSPI->NextEntryOffset);
    }

    if (!bPrinted)
        ConResMsgPrintf(StdOut, 0, IDS_NO_MATCHING_TASKS);

    HeapFree(GetProcessHeap(), 0, ProcessInfo);
    return TRUE;
}

INT GetOptionType(LPCWSTR szOption)
{
    if (szOption[0] != L'/' && szOption[0] != L'-')
    {
        return OPTION_INVALID;
    }
    szOption++;

    for (UINT i = 0; i < _countof(OptionList); i++)
    {
        if (!_wcsicmp(OptionList[i], szOption))
        {
            return i;
        }
    }
    return OPTION_INVALID;
}

static VOID PrintSyntaxError(UINT uID, ...)
{
    va_list args;

    va_start(args, uID);
    ConResMsgPrintfV(StdErr, 0, uID, &args);
    va_end(args);
    ConResMsgPrintf(StdErr, 0, IDS_TYPE_HELP);
}

BOOL ProcessArguments(INT argc, WCHAR **argv)
{
    static const LPCWSTR Formats[] = { L"TABLE", L"LIST", L"CSV" };
    BOOL Seen[_countof(OptionList)] = { FALSE };
    TASKLIST_OPTIONS Options;
    BOOL bResult = FALSE;
    UINT ModeCount = 0;

    RtlZeroMemory(&Options, sizeof(Options));
    Options.Format = FormatTable;
    Options.Mode = ModeDefault;

    Options.Filters = HeapAlloc(GetProcessHeap(), 0, max(argc, 1) * sizeof(*Options.Filters));
    if (!Options.Filters)
    {
        ConResMsgPrintf(StdErr, 0, IDS_OUT_OF_MEMORY);
        return FALSE;
    }

    for (INT i = 1; i < argc; i++)
    {
        INT Option = GetOptionType(argv[i]);

        if (Option == OPTION_INVALID)
        {
            PrintSyntaxError(IDS_INVALID_OPTION, argv[i]);
            goto Cleanup;
        }

        // only /FI may be given more than once
        if (Option != OPTION_FILTER)
        {
            if (Seen[Option])
            {
                ConResMsgPrintf(StdErr, 0, IDS_OPTION_TOO_MUCH, argv[i], 1);
                ConResMsgPrintf(StdErr, 0, IDS_TYPE_HELP);
                goto Cleanup;
            }
            Seen[Option] = TRUE;
        }

        switch (Option)
        {
            case OPTION_HELP:
                break;

            case OPTION_NOHEADER:
                Options.NoHeader = TRUE;
                break;

            case OPTION_FILTER:
                if (i + 1 >= argc)
                {
                    PrintSyntaxError(IDS_VALUE_EXPECTED, argv[i]);
                    goto Cleanup;
                }
                if (!ParseFilter(argv[++i], &Options.Filters[Options.FilterCount]))
                {
                    ConResMsgPrintf(StdErr, 0, IDS_FILTER_INVALID);
                    goto Cleanup;
                }
                Options.FilterCount++;
                break;

            case OPTION_FORMAT:
            {
                UINT f;

                if (i + 1 >= argc)
                {
                    PrintSyntaxError(IDS_VALUE_EXPECTED, argv[i]);
                    goto Cleanup;
                }
                i++;
                for (f = 0; f < _countof(Formats); f++)
                {
                    if (!_wcsicmp(argv[i], Formats[f]))
                        break;
                }
                if (f == _countof(Formats))
                {
                    PrintSyntaxError(IDS_INVALID_VALUE, argv[i], argv[i - 1]);
                    goto Cleanup;
                }
                Options.Format = (OUTPUT_FORMAT)f;
                break;
            }

            case OPTION_VERBOSE:
                Options.Mode = ModeVerbose;
                ModeCount++;
                break;

            case OPTION_SERVICES:
                Options.Mode = ModeServices;
                ModeCount++;
                break;

            case OPTION_MODULES:
                Options.Mode = ModeModules;
                ModeCount++;
                // the module name is optional; the next token is the pattern verbatim, even "/svc"
                if (i + 1 < argc)
                    Options.ModulePattern = argv[++i];
                break;
        }
    }

    if (Seen[OPTION_HELP])
    {
        if (argc > 2) // any arguments other than -? exists
        {
            ConResMsgPrintf(StdErr, 0, IDS_INVALID_SYNTAX);
            ConResMsgPrintf(StdErr, 0, IDS_USAGE);
        }
        else
        {
            ConResMsgPrintf(StdOut, 0, IDS_USAGE);
            ConResMsgPrintf(StdOut, 0, IDS_DESCRIPTION);
            bResult = TRUE;
        }
        goto Cleanup;
    }

    if (ModeCount > 1)
    {
        PrintSyntaxError(IDS_EXCLUSIVE_OPTIONS);
        goto Cleanup;
    }

    if (Options.NoHeader && Options.Format == FormatList)
    {
        PrintSyntaxError(IDS_NOHEADER_LIST);
        goto Cleanup;
    }

    bResult = EnumProcessAndPrint(&Options);

Cleanup:
    HeapFree(GetProcessHeap(), 0, Options.Filters);
    return bResult;
}

int wmain(int argc, WCHAR **argv)
{
    /* Initialize the Console Standard Streams */
    ConInitStdStreams();

    if (!ProcessArguments(argc, argv))
    {
        return 1;
    }
    return 0;
}
