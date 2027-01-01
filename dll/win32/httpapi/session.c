/*
 * PROJECT:     LiberNT HTTP Server API
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Process initialization, server sessions and URL group ownership
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <http.h>
#include <windows.h>
#include <winsvc.h>
#include <winioctl.h>
#include <drivers/http/httpqueue.h>

#define HTTP_MAX_OBJECTS 4096

typedef struct _HTTP_OBJECT
{
    HTTP_OPAQUE_ID Id;
    HTTP_SERVER_SESSION_ID Parent;
} HTTP_OBJECT;

static SRWLOCK HttpLock = SRWLOCK_INIT;
static ULONG ServerReferences, ConfigReferences;
static HTTP_OBJECT Objects[HTTP_MAX_OBJECTS];
static HTTP_OPAQUE_ID NextId = 1;

static BOOL
HttpValidVersion(HTTPAPI_VERSION Version)
{
    return Version.HttpApiMinorVersion == 0 &&
           (Version.HttpApiMajorVersion == 1 || Version.HttpApiMajorVersion == 2);
}

ULONG WINAPI
HttpInitialize(HTTPAPI_VERSION Version, ULONG Flags, void *Reserved)
{
    ULONG Error = ERROR_SUCCESS;

    if (!HttpValidVersion(Version))
        return ERROR_INVALID_DLL;
    if (Reserved || (Flags & ~(HTTP_INITIALIZE_SERVER | HTTP_INITIALIZE_CONFIG)))
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockExclusive(&HttpLock);
    if (((Flags & HTTP_INITIALIZE_SERVER) && ServerReferences == MAXDWORD) ||
        ((Flags & HTTP_INITIALIZE_CONFIG) && ConfigReferences == MAXDWORD))
        Error = ERROR_ARITHMETIC_OVERFLOW;
    else
    {
        if (Flags & HTTP_INITIALIZE_SERVER)
            ServerReferences++;
        if (Flags & HTTP_INITIALIZE_CONFIG)
            ConfigReferences++;
    }
    ReleaseSRWLockExclusive(&HttpLock);
    return Error;
}

ULONG WINAPI
HttpTerminate(ULONG Flags, void *Reserved)
{
    if (Reserved || (Flags & ~(HTTP_INITIALIZE_SERVER | HTTP_INITIALIZE_CONFIG)))
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockExclusive(&HttpLock);
    if ((Flags & HTTP_INITIALIZE_CONFIG) && ConfigReferences)
        ConfigReferences--;
    if ((Flags & HTTP_INITIALIZE_SERVER) && ServerReferences && !--ServerReferences)
        ZeroMemory(Objects, sizeof(Objects));
    ReleaseSRWLockExclusive(&HttpLock);
    return ERROR_SUCCESS;
}

static HTTP_OBJECT *
HttpLookupLocked(HTTP_OPAQUE_ID Id, BOOL Group)
{
    ULONG Index;

    if (Id)
    {
        for (Index = 0; Index < HTTP_MAX_OBJECTS; Index++)
        {
            if (Objects[Index].Id == Id && (Objects[Index].Parent != 0) == Group)
                return &Objects[Index];
        }
    }
    return NULL;
}

static ULONG
HttpCreateObject(HTTP_SERVER_SESSION_ID Parent, HTTP_OPAQUE_ID *Id, BOOL ValidVersion)
{
    ULONG Index;
    ULONG Error = ERROR_NO_SYSTEM_RESOURCES;
    HTTP_OPAQUE_ID Created = 0;

    if (!Id)
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockExclusive(&HttpLock);
    if (!ServerReferences)
        Error = ERROR_INVALID_HANDLE;
    else if (!ValidVersion)
        Error = ERROR_REVISION_MISMATCH;
    else if (Parent && !HttpLookupLocked(Parent, FALSE))
        Error = ERROR_INVALID_PARAMETER;
    else if (NextId)
    {
        for (Index = 0; Index < HTTP_MAX_OBJECTS; Index++)
        {
            if (!Objects[Index].Id)
            {
                Objects[Index].Parent = Parent;
                Objects[Index].Id = Created = NextId++;
                Error = ERROR_SUCCESS;
                break;
            }
        }
    }
    ReleaseSRWLockExclusive(&HttpLock);
    if (!Error)
        *Id = Created;
    return Error;
}

ULONG WINAPI
HttpCreateServerSession(HTTPAPI_VERSION Version, HTTP_SERVER_SESSION_ID *Id, ULONG Reserved)
{
    if (Reserved)
        return ERROR_INVALID_PARAMETER;
    return HttpCreateObject(0, Id, HttpValidVersion(Version));
}

ULONG WINAPI
HttpCreateUrlGroup(HTTP_SERVER_SESSION_ID Session, HTTP_URL_GROUP_ID *Id, ULONG Reserved)
{
    if (!Session || Reserved)
        return ERROR_INVALID_PARAMETER;
    return HttpCreateObject(Session, Id, TRUE);
}

static ULONG
HttpCloseObject(HTTP_OPAQUE_ID Id, BOOL Group)
{
    HTTP_OBJECT *Object;
    ULONG Index, Error;

    AcquireSRWLockExclusive(&HttpLock);
    Object = HttpLookupLocked(Id, Group);
    if (!Object)
        Error = ServerReferences ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE;
    else
    {
        if (!Group)
        {
            for (Index = 0; Index < HTTP_MAX_OBJECTS; Index++)
            {
                if (Objects[Index].Parent == Id)
                    ZeroMemory(&Objects[Index], sizeof(Objects[Index]));
            }
        }
        ZeroMemory(Object, sizeof(*Object));
        Error = ERROR_SUCCESS;
    }
    ReleaseSRWLockExclusive(&HttpLock);
    return Error;
}

ULONG WINAPI
HttpCloseServerSession(HTTP_SERVER_SESSION_ID Id)
{
    return HttpCloseObject(Id, FALSE);
}

ULONG WINAPI
HttpCloseUrlGroup(HTTP_URL_GROUP_ID Id)
{
    return HttpCloseObject(Id, TRUE);
}

static ULONG
HttpOpenQueue(HANDLE *Handle)
{
    HANDLE Queue;
    SC_HANDLE Manager, Service;
    DWORD Error;

    Queue = CreateFileW(HTTP_QUEUE_PATH, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (Queue == INVALID_HANDLE_VALUE)
    {
        Error = GetLastError();
        if (Error != ERROR_FILE_NOT_FOUND && Error != ERROR_PATH_NOT_FOUND)
            return Error;
        Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
        if (!Manager)
            return GetLastError();
        Service = OpenServiceW(Manager, L"HTTP", SERVICE_START);
        Error = Service ? ERROR_SUCCESS : GetLastError();
        CloseServiceHandle(Manager);
        if (!Service)
            return Error;
        if (!StartServiceW(Service, 0, NULL))
            Error = GetLastError();
        CloseServiceHandle(Service);
        if (Error && Error != ERROR_SERVICE_ALREADY_RUNNING)
            return Error;
        Queue = CreateFileW(HTTP_QUEUE_PATH, GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (Queue == INVALID_HANDLE_VALUE)
            return GetLastError();
    }
    *Handle = Queue;
    return ERROR_SUCCESS;
}

ULONG WINAPI
HttpCreateRequestQueue(HTTPAPI_VERSION Version, const WCHAR *Name, SECURITY_ATTRIBUTES *Attributes,
                       ULONG Flags, HANDLE *Handle)
{
    BOOL Ready;

    if (!Handle)
        return ERROR_INVALID_PARAMETER;
    *Handle = NULL;
    AcquireSRWLockShared(&HttpLock);
    Ready = ServerReferences != 0;
    ReleaseSRWLockShared(&HttpLock);
    if (!Ready)
        return ERROR_DLL_INIT_FAILED;
    if (!HttpValidVersion(Version))
        return ERROR_REVISION_MISMATCH;
    if ((Flags & ~(HTTP_CREATE_REQUEST_QUEUE_FLAG_OPEN_EXISTING | HTTP_CREATE_REQUEST_QUEUE_FLAG_CONTROLLER)) ||
        (Flags && (!Name || !*Name)))
        return ERROR_INVALID_PARAMETER;
    if (Name || Attributes || Flags)
        return ERROR_NOT_SUPPORTED;
    return HttpOpenQueue(Handle);
}

ULONG WINAPI
HttpCreateHttpHandle(PHANDLE Handle, ULONG Reserved)
{
    HTTPAPI_VERSION Version = HTTPAPI_VERSION_1;

    if (Reserved)
        return ERROR_INVALID_PARAMETER;
    return HttpCreateRequestQueue(Version, NULL, NULL, 0, Handle);
}

static ULONG
HttpQueueControl(HANDLE Queue, DWORD Code)
{
    OVERLAPPED Overlapped = {0};
    DWORD Signature = 0, Bytes = 0, Error = ERROR_SUCCESS;
    HANDLE Event = CreateEventW(NULL, TRUE, FALSE, NULL);

    if (!Event)
        return GetLastError();
    Overlapped.hEvent = (HANDLE)((ULONG_PTR)Event | 1);
    if (!DeviceIoControl(Queue, Code, NULL, 0, &Signature, sizeof(Signature), &Bytes, &Overlapped))
    {
        Error = GetLastError();
        if (Error == ERROR_IO_PENDING)
            Error = GetOverlappedResult(Queue, &Overlapped, &Bytes, TRUE) ? ERROR_SUCCESS : GetLastError();
    }
    CloseHandle(Event);
    if (!Error && Code == IOCTL_HTTP_QUEUE_CHECK &&
        (Bytes != sizeof(Signature) || Signature != HTTP_QUEUE_SIGNATURE))
        return ERROR_INVALID_HANDLE;
    return Error;
}

ULONG WINAPI
HttpShutdownRequestQueue(HANDLE Queue)
{
    ULONG Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    return Error ? Error : HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_SHUTDOWN);
}

ULONG WINAPI
HttpCloseRequestQueue(HANDLE Queue)
{
    ULONG Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);

    if (Error)
        return Error;
    return CloseHandle(Queue) ? ERROR_SUCCESS : GetLastError();
}

ULONG WINAPI
HttpReceiveHttpRequest(HANDLE Queue, HTTP_REQUEST_ID Id, ULONG Flags, HTTP_REQUEST *Request,
                       ULONG Size, ULONG *Returned, OVERLAPPED *Overlapped)
{
    DWORD Bytes = 0;
    ULONG Error;

    if (!Request || Size < sizeof(HTTP_REQUEST_V1))
        return ERROR_INVALID_PARAMETER;
    if (Id || Flags || !Overlapped || Size > HTTP_QUEUE_MAX_RECEIVE)
        return ERROR_NOT_SUPPORTED;
    Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    if (Error)
        return Error;
    if (!DeviceIoControl(Queue, IOCTL_HTTP_QUEUE_RECEIVE, NULL, 0, Request, Size, &Bytes, Overlapped))
        return GetLastError();
    if (Returned)
        *Returned = Bytes;
    return ERROR_SUCCESS;
}
