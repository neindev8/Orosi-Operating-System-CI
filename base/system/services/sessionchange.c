/*
 * PROJECT:     Orosi Service Control Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tell services about changes of Windows sessions
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "services.h"

#define NDEBUG
#include <debug.h>

/* Changes that are not told yet. More than this means nobody takes them, and new ones are refused. */
#define MAX_PENDING_CHANGES 64

typedef struct _SESSION_CHANGE
{
    LIST_ENTRY ListEntry;
    DWORD dwEventType;
    WTSSESSION_NOTIFICATION Notification;
} SESSION_CHANGE, *PSESSION_CHANGE;

static LIST_ENTRY PendingChanges;
static ULONG PendingCount;
static CRITICAL_SECTION PendingLock;
static HANDLE hPendingEvent;


static
DWORD
ScmSendSessionChange(
    _In_ PSERVICE pService,
    _In_ HANDLE hControlPipe,
    _In_ DWORD dwEventType,
    _In_ const WTSSESSION_NOTIFICATION *pNotification)
{
    PSCM_CONTROL_PACKET ControlPacket;
    DWORD PacketSize;
    ULONG_PTR Ptr;
    DWORD dwError;

    /* The packet: header, event type, event data and service name, as for the controls of Plug and Play */
    PacketSize = ALIGN_UP(sizeof(SCM_CONTROL_PACKET) + sizeof(DWORD) + sizeof(*pNotification), DWORD);
    PacketSize += (DWORD)((wcslen(pService->lpServiceName) + 1) * sizeof(WCHAR));

    ControlPacket = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, PacketSize);
    if (!ControlPacket)
        return ERROR_NOT_ENOUGH_MEMORY;

    ControlPacket->dwSize = PacketSize;
    ControlPacket->dwControl = SERVICE_CONTROL_SESSIONCHANGE;
    ControlPacket->hServiceStatus = pService->dwStatusHandle;
    ControlPacket->dwServiceTag = pService->dwServiceTag;

    Ptr = (ULONG_PTR)ControlPacket + sizeof(SCM_CONTROL_PACKET);
    RtlCopyMemory((PVOID)Ptr, &dwEventType, sizeof(dwEventType));
    RtlCopyMemory((PVOID)(Ptr + sizeof(dwEventType)), pNotification, sizeof(*pNotification));

    ControlPacket->dwServiceNameOffset = ALIGN_UP(sizeof(SCM_CONTROL_PACKET) + sizeof(DWORD) + sizeof(*pNotification), DWORD);
    wcscpy((PWSTR)((ULONG_PTR)ControlPacket + ControlPacket->dwServiceNameOffset), pService->lpServiceName);

    dwError = ScmSendControlPacket(hControlPipe,
                                   pService->lpServiceName,
                                   SERVICE_CONTROL_SESSIONCHANGE,
                                   PacketSize,
                                   ControlPacket);

    HeapFree(GetProcessHeap(), 0, ControlPacket);
    return dwError;
}


static
VOID
ScmTellServices(
    _In_ DWORD dwEventType,
    _In_ const WTSSESSION_NOTIFICATION *pNotification)
{
    PLIST_ENTRY ServiceEntry;
    PSERVICE pService;
    PSERVICE *Services;
    HANDLE *Pipes = NULL;
    DWORD dwCount = 0, dwSize = 0, i;

    /* Take a reference on each service that wants the change, then tell them without the database lock */
    ScmLockDatabaseShared();

    for (ServiceEntry = ServiceListHead.Flink; ServiceEntry != &ServiceListHead; ServiceEntry = ServiceEntry->Flink)
        dwSize++;

    Services = HeapAlloc(GetProcessHeap(), 0, (dwSize ? dwSize : 1) * sizeof(PSERVICE));
    if (Services)
        Pipes = HeapAlloc(GetProcessHeap(), 0, (dwSize ? dwSize : 1) * sizeof(HANDLE));
    if (Services && Pipes)
    {
        for (ServiceEntry = ServiceListHead.Flink; ServiceEntry != &ServiceListHead; ServiceEntry = ServiceEntry->Flink)
        {
            pService = CONTAINING_RECORD(ServiceEntry, SERVICE, ServiceListEntry);
            if ((pService->Status.dwServiceType & SERVICE_DRIVER) == 0 &&
                pService->Status.dwCurrentState == SERVICE_RUNNING &&
                (pService->Status.dwControlsAccepted & SERVICE_ACCEPT_SESSIONCHANGE) != 0 &&
                pService->lpImage != NULL &&
                /* The image can go once the lock is dropped; its own copy of the pipe stays valid */
                DuplicateHandle(GetCurrentProcess(), pService->lpImage->hControlPipe,
                                GetCurrentProcess(), &Pipes[dwCount], 0, FALSE, DUPLICATE_SAME_ACCESS))
            {
                ScmReferenceService(pService);
                Services[dwCount++] = pService;
            }
        }
    }

    ScmUnlockDatabase();
    DbgPrint("WLT TellServices ev=%lu count=%lu\n", dwEventType, dwCount);

    if (!Services || !Pipes)
    {
        if (Services)
            HeapFree(GetProcessHeap(), 0, Services);
        return;
    }

    for (i = 0; i < dwCount; i++)
    {
        DWORD dwError = ScmSendSessionChange(Services[i], Pipes[i], dwEventType, pNotification);
        if (dwError != ERROR_SUCCESS)
            DPRINT1("Service %S did not take session change %lu: %lu\n", Services[i]->lpServiceName, dwEventType, dwError);
        CloseHandle(Pipes[i]);
    }

    ScmLockDatabaseExclusive();
    for (i = 0; i < dwCount; i++)
        ScmDereferenceService(Services[i]);
    ScmUnlockDatabase();

    HeapFree(GetProcessHeap(), 0, Pipes);
    HeapFree(GetProcessHeap(), 0, Services);
}


/* One thread tells all changes in the order they came, so the caller never waits for a service */
static
DWORD
WINAPI
ScmSessionChangeThread(
    _In_ PVOID Parameter)
{
    PSESSION_CHANGE Change;

    UNREFERENCED_PARAMETER(Parameter);

    for (;;)
    {
        WaitForSingleObject(hPendingEvent, INFINITE);

        for (;;)
        {
            EnterCriticalSection(&PendingLock);
            if (IsListEmpty(&PendingChanges))
            {
                LeaveCriticalSection(&PendingLock);
                break;
            }
            Change = CONTAINING_RECORD(RemoveHeadList(&PendingChanges), SESSION_CHANGE, ListEntry);
            PendingCount--;
            LeaveCriticalSection(&PendingLock);

            ScmTellServices(Change->dwEventType, &Change->Notification);
            HeapFree(GetProcessHeap(), 0, Change);
        }
    }

    return 0;
}


VOID
ScmInitSessionChange(VOID)
{
    HANDLE hThread;

    InitializeListHead(&PendingChanges);
    InitializeCriticalSection(&PendingLock);

    hPendingEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!hPendingEvent)
    {
        DPRINT1("No event for session changes: %lu\n", GetLastError());
        return;
    }

    hThread = CreateThread(NULL, 0, ScmSessionChangeThread, NULL, 0, NULL);
    if (!hThread)
    {
        DPRINT1("No thread for session changes: %lu\n", GetLastError());
        CloseHandle(hPendingEvent);
        hPendingEvent = NULL;
        return;
    }
    CloseHandle(hThread);
}


DWORD
ScmQueueSessionChange(
    _In_ DWORD dwEventType,
    _In_ const WTSSESSION_NOTIFICATION *pNotification)
{
    PSESSION_CHANGE Change;

    if (!hPendingEvent)
        return ERROR_SERVICE_NOT_ACTIVE;

    Change = HeapAlloc(GetProcessHeap(), 0, sizeof(*Change));
    if (!Change)
        return ERROR_NOT_ENOUGH_MEMORY;

    Change->dwEventType = dwEventType;
    Change->Notification = *pNotification;

    EnterCriticalSection(&PendingLock);
    if (PendingCount >= MAX_PENDING_CHANGES)
    {
        LeaveCriticalSection(&PendingLock);
        HeapFree(GetProcessHeap(), 0, Change);
        return ERROR_NOT_ENOUGH_QUOTA;
    }
    InsertTailList(&PendingChanges, &Change->ListEntry);
    PendingCount++;
    LeaveCriticalSection(&PendingLock);

    SetEvent(hPendingEvent);
    return ERROR_SUCCESS;
}
