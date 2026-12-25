/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             base/services/thmsvc/thmserver.c
 * PURPOSE:          Themes server
 * PROGRAMMER:       Giannis Adamopoulos
 */

/*
 * NOTE:
 * ThemeWaitForServiceReady and ThemeWatchForStart are called from winlogon
 * so all the functions in this file run in the context of winlogon
 */

/* INCLUDES *****************************************************************/

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <uxtheme.h>
#include <uxundoc.h>
#include <wine/debug.h>

WINE_DEFAULT_DEBUG_CHANNEL(shsvcs);

/* GLOBALS ******************************************************************/

static WCHAR ServiceName[] = L"Themes";

HANDLE hThemeStartWaitObject, hThemeStopWaitObject, hThemeServiceWaitObject;
HANDLE hStartEvent, hStopEvent, hServiceProcess;

/* Bumped by every start; a stop or died callback of an older generation stands down. */
static ULONG s_StartGeneration;
static CRITICAL_SECTION s_ThemeWatchLock;

BOOL WINAPI ThemeWatchForStart(VOID);

/* TEMPORARY diagnostic instrumentation (WATCH markers), not for landing. */
static VOID
WatchDbg(const char *fmt, ...)
{
    char buf[300];
    va_list ap;
    FILE *f;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    f = fopen("C:\\WATCH.LOG", "a");
    if (f) { fprintf(f, "WATCH %s\n", buf); fclose(f); }
    f = fopen("COM1", "a");
    if (f) { fprintf(f, "WATCH %s\n", buf); fclose(f); }
}

#define WATCH_WRAP(what, call) \
    do { \
        ULONG _Code = 0; ULONG_PTR _P0 = 0, _P1 = 0, _Addr = 0; \
        WatchDbg(what " enter tid=%lu", GetCurrentThreadId()); \
        __try { call; } \
        __except (CopyExcInfo(GetExceptionInformation(), &_Code, &_P0, &_P1, &_Addr), EXCEPTION_EXECUTE_HANDLER) \
        { \
            WatchDbg(what " FAULT code=%08lx p0=%p p1=%p addr=%p", _Code, (PVOID)_P0, (PVOID)_P1, (PVOID)_Addr); \
        } \
        WatchDbg(what " leave"); \
    } while (0)

static int
CopyExcInfo(PEXCEPTION_POINTERS ep, ULONG *code, ULONG_PTR *p0, ULONG_PTR *p1, ULONG_PTR *addr)
{
    if (ep && ep->ExceptionRecord)
    {
        *code = ep->ExceptionRecord->ExceptionCode;
        *p0 = ep->ExceptionRecord->ExceptionInformation[0];
        *p1 = ep->ExceptionRecord->ExceptionInformation[1];
        *addr = (ULONG_PTR)ep->ExceptionRecord->ExceptionAddress;
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

/* FUNCTIONS *****************************************************************/

static
HANDLE
GetThemeServiceProcessHandle(VOID)
{
    SC_HANDLE scm, service;
    SERVICE_STATUS_PROCESS status;
    DWORD dummy;
    HANDLE ret;

    if (!(scm = OpenSCManagerW( NULL, NULL, 0 )))
    {
        ERR( "failed to open service manager\n" );
        return NULL;
    }
    if (!(service = OpenServiceW( scm, ServiceName, SERVICE_QUERY_STATUS )))
    {
        ERR( "failed to open themes service\n" );
        CloseServiceHandle( scm );
        return NULL;
    }

    if (!QueryServiceStatusEx( service, SC_STATUS_PROCESS_INFO,
                                  (BYTE *)&status, sizeof(status), &dummy ))
    {
        ERR("QueryServiceStatusEx failed\n");
        CloseServiceHandle( service );
        CloseServiceHandle( scm );
        return NULL;
    }

    ret = OpenProcess(SYNCHRONIZE, FALSE, status.dwProcessId);

    CloseServiceHandle( service );
    CloseServiceHandle( scm );

    return ret;
}

static
VOID
CALLBACK
ThemeStopCallback(PVOID lpParameter, BOOLEAN TimerOrWaitFired)
{
    WatchDbg("stopcb enter gen=%lu cur=%lu tid=%lu", (ULONG)(ULONG_PTR)lpParameter, s_StartGeneration, GetCurrentThreadId());
    EnterCriticalSection(&s_ThemeWatchLock);

    /* A newer start already ran: its state is the live one, leave it alone. */
    if ((ULONG)(ULONG_PTR)lpParameter != s_StartGeneration)
    {
        WatchDbg("stopcb stale gen stand down");
        LeaveCriticalSection(&s_ThemeWatchLock);
        return;
    }

    /* A wait must leave before its handle: a recycled value could be waited on. */
    if (hThemeServiceWaitObject)
    {
        UnregisterWait(hThemeServiceWaitObject);
        hThemeServiceWaitObject = NULL;
    }
    CloseHandle(hServiceProcess);
    hServiceProcess = NULL;

    WATCH_WRAP("stopcb hooks-remove", ThemeHooksRemove());

    WatchDbg("stopcb done");
    LeaveCriticalSection(&s_ThemeWatchLock);
}

static
VOID
CALLBACK
ThemeServiceDiedCallback(PVOID lpParameter, BOOLEAN TimerOrWaitFired)
{
    WatchDbg("diedcb enter gen=%lu cur=%lu tid=%lu", (ULONG)(ULONG_PTR)lpParameter, s_StartGeneration, GetCurrentThreadId());
    EnterCriticalSection(&s_ThemeWatchLock);

    if ((ULONG)(ULONG_PTR)lpParameter != s_StartGeneration)
    {
        WatchDbg("diedcb stale gen stand down");
        LeaveCriticalSection(&s_ThemeWatchLock);
        return;
    }

    hThemeServiceWaitObject = NULL;
    CloseHandle(hServiceProcess);
    hServiceProcess = NULL;
    UnregisterWait(hThemeStopWaitObject);
    WATCH_WRAP("diedcb hooks-remove", ThemeHooksRemove());

    WatchDbg("diedcb done");
    LeaveCriticalSection(&s_ThemeWatchLock);
}

static
VOID
CALLBACK
ThemeStartCallback(PVOID lpParameter, BOOLEAN TimerOrWaitFired)
{
    ULONG Generation = InterlockedIncrement((volatile LONG *)&s_StartGeneration);
    UINT i;

    WatchDbg("startcb begin gen=%lu tid=%lu", Generation, GetCurrentThreadId());
    EnterCriticalSection(&s_ThemeWatchLock);

    /* Manual-reset start event: consume it so the re-armed wait fires once per start. */
    ResetEvent(hStartEvent);

    if (hThemeServiceWaitObject)
    {
        UnregisterWait(hThemeServiceWaitObject);
        hThemeServiceWaitObject = NULL;
    }
    if (hServiceProcess)
    {
        CloseHandle(hServiceProcess);
        hServiceProcess = NULL;
    }

    WATCH_WRAP("startcb hooks-install", ThemeHooksInstall());

    /* The stop wait must exist even without a process handle, or net stop cannot drop the hooks. */
    RegisterWaitForSingleObject(&hThemeStopWaitObject, hStopEvent, ThemeStopCallback, (PVOID)(ULONG_PTR)Generation, INFINITE, WT_EXECUTEONLYONCE);

    for (i = 0; i < 50 && !hServiceProcess; ++i)
    {
        hServiceProcess = GetThemeServiceProcessHandle();
        if (!hServiceProcess)
            Sleep(100);
    }

    if (hServiceProcess)
        RegisterWaitForSingleObject(&hThemeServiceWaitObject, hServiceProcess, ThemeServiceDiedCallback, (PVOID)(ULONG_PTR)Generation, INFINITE, WT_EXECUTEONLYONCE);

    /* Re-arm the consumed one-shot wait; a set during this callback stays set and fires it. */
    UnregisterWait(hThemeStartWaitObject);
    RegisterWaitForSingleObject(&hThemeStartWaitObject, hStartEvent, ThemeStartCallback, NULL, INFINITE, WT_EXECUTEONLYONCE);

    WatchDbg("startcb done");
    LeaveCriticalSection(&s_ThemeWatchLock);
}

BOOL
WINAPI
ThemeWatchForStart(VOID)
{
    if (!hStartEvent)
    {
        hStartEvent = CreateEventW(NULL, TRUE, FALSE, L"Global\\ThemeStartEvent");
        hStopEvent = CreateEventW(NULL, TRUE, FALSE, L"Global\\ThemeStopEvent");
        InitializeCriticalSection(&s_ThemeWatchLock);
    }

    RegisterWaitForSingleObject(&hThemeStartWaitObject, hStartEvent, ThemeStartCallback, NULL, INFINITE, WT_EXECUTEONLYONCE);

    return TRUE;
}

DWORD
WINAPI
ThemeWaitForServiceReady(DWORD dwTimeout)
{
    SC_HANDLE scm, service;
    SERVICE_STATUS_PROCESS status;
    BOOL ret = FALSE;
    DWORD start_time = GetTickCount();

    TRACE("\n");

    if (!(scm = OpenSCManagerW( NULL, NULL, 0 )))
    {
        ERR( "failed to open service manager\n" );
        return FALSE;
    }
    if (!(service = OpenServiceW( scm, ServiceName, SERVICE_QUERY_STATUS )))
    {
        ERR( "failed to open themes service\n" );
        CloseServiceHandle( scm );
        return FALSE;
    }

    while(TRUE)
    {
        DWORD dummy;

        if (!QueryServiceStatusEx( service, SC_STATUS_PROCESS_INFO,
                                  (BYTE *)&status, sizeof(status), &dummy ))
            break;
        if (status.dwCurrentState == SERVICE_RUNNING)
        {
            ret = TRUE;
            break;
        }
        if (status.dwCurrentState != SERVICE_START_PENDING)
        {
            break;
        }

        if (GetTickCount() - start_time > dwTimeout)
        {
            break;
        }
        Sleep( 100 );
    };

    CloseServiceHandle( service );
    CloseServiceHandle( scm );
    return ret;
}

/* EOF */
