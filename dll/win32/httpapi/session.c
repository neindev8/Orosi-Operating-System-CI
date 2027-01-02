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
#include <strsafe.h>

#define HTTP_MAX_OBJECTS 4096

typedef struct _HTTP_OBJECT
{
    HTTP_OPAQUE_ID Id;
    HTTP_SERVER_SESSION_ID Parent;
    HANDLE Queue;
    HTTP_QUEUE_ROUTE Route;
} HTTP_OBJECT;

static SRWLOCK HttpLock = SRWLOCK_INIT;
static ULONG ServerReferences, ConfigReferences;
static HTTP_OBJECT Objects[HTTP_MAX_OBJECTS];
static HTTP_OPAQUE_ID NextId = 1;

static ULONG
HttpControlInput(HANDLE Queue, DWORD Code, PVOID Input, ULONG Size);

static void
HttpReleaseObject(HTTP_OBJECT *Object)
{
    if (Object->Queue)
    {
        if (Object->Route.Port)
            HttpControlInput(Object->Queue, IOCTL_HTTP_UNLISTEN, &Object->Route, sizeof(Object->Route));
        CloseHandle(Object->Queue);
    }
    ZeroMemory(Object, sizeof(*Object));
}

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
    ULONG Index;
    if (Reserved || (Flags & ~(HTTP_INITIALIZE_SERVER | HTTP_INITIALIZE_CONFIG)))
        return ERROR_INVALID_PARAMETER;

    AcquireSRWLockExclusive(&HttpLock);
    if ((Flags & HTTP_INITIALIZE_CONFIG) && ConfigReferences)
        ConfigReferences--;
    if ((Flags & HTTP_INITIALIZE_SERVER) && ServerReferences && !--ServerReferences)
        for (Index = 0; Index < HTTP_MAX_OBJECTS; Index++)
            HttpReleaseObject(&Objects[Index]);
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
                    HttpReleaseObject(&Objects[Index]);
            }
        }
        HttpReleaseObject(Object);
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
HttpControlSync(HANDLE Queue, DWORD Code, PVOID Input, ULONG Size,
                PVOID Output, ULONG Capacity, DWORD *Transferred)
{
    OVERLAPPED Overlapped = {0};
    DWORD Bytes = 0, Error = ERROR_SUCCESS;
    HANDLE Event = CreateEventW(NULL, TRUE, FALSE, NULL);

    if (!Event)
        return GetLastError();
    Overlapped.hEvent = (HANDLE)((ULONG_PTR)Event | 1);
    if (!DeviceIoControl(Queue, Code, Input, Size, Output, Capacity, &Bytes, &Overlapped))
    {
        Error = GetLastError();
        if (Error == ERROR_IO_PENDING)
            Error = GetOverlappedResult(Queue, &Overlapped, &Bytes, TRUE) ? ERROR_SUCCESS : GetLastError();
    }
    CloseHandle(Event);
    if ((!Error || Error == ERROR_MORE_DATA) && Transferred)
        *Transferred = Bytes;
    return Error;
}

static ULONG
HttpControlInput(HANDLE Queue, DWORD Code, PVOID Input, ULONG Size)
{
    DWORD Signature = 0, Bytes = 0;
    ULONG Error;

    if ((Code == IOCTL_HTTP_LISTEN || Code == IOCTL_HTTP_UNLISTEN) &&
        Size == sizeof(HTTP_QUEUE_ROUTE) && !((HTTP_QUEUE_ROUTE *)Input)->PathLength)
        Size = FIELD_OFFSET(HTTP_QUEUE_ROUTE, PathLength);
    Error = HttpControlSync(Queue, Code, Input, Size, &Signature, sizeof(Signature), &Bytes);

    if (!Error && Code == IOCTL_HTTP_QUEUE_CHECK &&
        (Bytes != sizeof(Signature) || Signature != HTTP_QUEUE_SIGNATURE))
        return ERROR_INVALID_HANDLE;
    return Error;
}

static ULONG
HttpQueueControl(HANDLE Queue, DWORD Code)
{
    return HttpControlInput(Queue, Code, NULL, 0);
}

static ULONG
HttpLoopbackRoute(PCWSTR Url, HTTP_QUEUE_ROUTE *Route)
{
    static const WCHAR Prefix[] = L"http://127.0.0.1:";
    ULONG Port = 0;

    if (!Url)
        return ERROR_INVALID_PARAMETER;
    if (wcsncmp(Url, Prefix, ARRAYSIZE(Prefix) - 1))
        return ERROR_NOT_SUPPORTED;
    Url += ARRAYSIZE(Prefix) - 1;
    if (*Url == '0')
        return ERROR_INVALID_PARAMETER;
    while (*Url >= '0' && *Url <= '9')
    {
        Port = Port * 10 + *Url++ - '0';
        if (Port > 65535)
            return ERROR_INVALID_PARAMETER;
    }
    if (!Port || *Url != '/')
        return ERROR_INVALID_PARAMETER;
    if (Port < 1024)
        return ERROR_NOT_SUPPORTED;
    Route->Port = Port;
    if (!Url[1])
        return ERROR_SUCCESS;
    while (*Url)
    {
        WCHAR Ch = *Url++;
        if (Route->PathLength == ARRAYSIZE(Route->Path) || Ch > 127)
            return ERROR_NOT_SUPPORTED;
        if (Ch >= 'A' && Ch <= 'Z')
            Ch += 'a' - 'A';
        Route->Path[Route->PathLength++] = (CHAR)Ch;
    }
    if (Route->Path[Route->PathLength - 1] != '/')
        return ERROR_INVALID_PARAMETER;
    return ERROR_SUCCESS;
}

static ULONG
HttpLoopbackUrl(HANDLE Queue, PCWSTR Url, DWORD Code)
{
    HTTP_QUEUE_ROUTE Route = {0};
    ULONG Error = HttpLoopbackRoute(Url, &Route);
    if (Error)
        return Error;
    Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    return Error ? Error : HttpControlInput(Queue, Code, &Route, sizeof(Route));
}

ULONG WINAPI
HttpSetUrlGroupProperty(HTTP_URL_GROUP_ID Id, HTTP_SERVER_PROPERTY Property, void *Value, ULONG Length)
{
    HTTP_BINDING_INFO *Binding = Value;
    HTTP_OBJECT *Group;
    HANDLE Copy = NULL;
    ULONG Error = ERROR_SUCCESS;

    if (Property != HttpServerBindingProperty)
        return ERROR_NOT_SUPPORTED;
    if (!Binding || Length != sizeof(*Binding))
        return ERROR_INVALID_PARAMETER;
    if (Binding->Flags.Present)
    {
        if (!DuplicateHandle(GetCurrentProcess(), Binding->RequestQueueHandle,
                             GetCurrentProcess(), &Copy, 0, FALSE, DUPLICATE_SAME_ACCESS))
            return GetLastError();
        Error = HttpQueueControl(Copy, IOCTL_HTTP_QUEUE_CHECK);
        if (Error)
        {
            CloseHandle(Copy);
            return Error;
        }
    }
    AcquireSRWLockExclusive(&HttpLock);
    Group = HttpLookupLocked(Id, TRUE);
    if (!Group)
        Error = ERROR_INVALID_PARAMETER;
    else if (Group->Route.Port)
        Error = ERROR_BUSY;
    else
    {
        HANDLE Old = Group->Queue;
        Group->Queue = Copy;
        Copy = Old;
    }
    ReleaseSRWLockExclusive(&HttpLock);
    if (Copy)
        CloseHandle(Copy);
    return Error;
}

ULONG WINAPI
HttpAddUrlToUrlGroup(HTTP_URL_GROUP_ID Id, PCWSTR Url, HTTP_URL_CONTEXT Context, ULONG Reserved)
{
    HTTP_QUEUE_ROUTE Route = {0};
    HTTP_OBJECT *Group;
    ULONG Error;

    if (Reserved)
        return ERROR_INVALID_PARAMETER;
    Error = HttpLoopbackRoute(Url, &Route);
    if (Error)
        return Error;
    Route.Group = Id;
    Route.Context = Context;
    AcquireSRWLockExclusive(&HttpLock);
    Group = HttpLookupLocked(Id, TRUE);
    if (!Group)
        Error = ERROR_INVALID_PARAMETER;
    else if (!Group->Queue)
        Error = ERROR_NOT_SUPPORTED;
    else if (Group->Route.Port)
        Error = ERROR_ALREADY_EXISTS;
    else
    {
        Error = HttpControlInput(Group->Queue, IOCTL_HTTP_LISTEN, &Route, sizeof(Route));
        if (!Error)
            Group->Route = Route;
    }
    ReleaseSRWLockExclusive(&HttpLock);
    return Error;
}

ULONG WINAPI
HttpRemoveUrlFromUrlGroup(HTTP_URL_GROUP_ID Id, PCWSTR Url, ULONG Flags)
{
    HTTP_OBJECT *Group;
    ULONG Error = ERROR_SUCCESS;
    HTTP_QUEUE_ROUTE Route = {0};

    if (Flags & ~HTTP_URL_FLAG_REMOVE_ALL)
        return ERROR_INVALID_PARAMETER;
    if (!Flags && (Error = HttpLoopbackRoute(Url, &Route)))
        return Error;
    AcquireSRWLockExclusive(&HttpLock);
    Group = HttpLookupLocked(Id, TRUE);
    if (!Group)
        Error = ERROR_INVALID_PARAMETER;
    else if (!Flags && (Group->Route.Port != Route.Port ||
                        Group->Route.PathLength != Route.PathLength ||
                        memcmp(Group->Route.Path, Route.Path, Route.PathLength)))
        Error = ERROR_FILE_NOT_FOUND;
    else if (Group->Route.Port)
    {
        Error = HttpControlInput(Group->Queue, IOCTL_HTTP_UNLISTEN, &Group->Route, sizeof(Group->Route));
        if (!Error)
            ZeroMemory(&Group->Route, sizeof(Group->Route));
    }
    ReleaseSRWLockExclusive(&HttpLock);
    return Error;
}

ULONG WINAPI
HttpReceiveRequestEntityBody(HANDLE Queue, HTTP_REQUEST_ID Id, ULONG Flags, void *Buffer,
                             ULONG Size, ULONG *Returned, OVERLAPPED *Overlapped)
{
    ULONG Error;
    DWORD Bytes = 0;

    if (!Id || !Buffer || !Size || (!Overlapped && !Returned) ||
        (Flags & ~HTTP_RECEIVE_REQUEST_ENTITY_BODY_FLAG_FILL_BUFFER))
        return ERROR_INVALID_PARAMETER;
    if (Returned)
        *Returned = 0;
    Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    if (Error)
        return Error;
    Size = min(Size, HTTP_QUEUE_MAX_RECEIVE);
    if (!Overlapped)
        return HttpControlSync(Queue, IOCTL_HTTP_READ_ENTITY, &Id, sizeof(Id), Buffer, Size, Returned);
    if (!DeviceIoControl(Queue, IOCTL_HTTP_READ_ENTITY, &Id, sizeof(Id), Buffer, Size, &Bytes, Overlapped))
        return GetLastError();
    if (Returned)
        *Returned = Bytes;
    return ERROR_SUCCESS;
}

ULONG WINAPI
HttpCancelHttpRequest(HANDLE Queue, HTTP_REQUEST_ID Id, OVERLAPPED *Overlapped)
{
    DWORD Bytes;
    ULONG Error;

    if (!Id)
        return ERROR_INVALID_PARAMETER;
    Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    if (Error)
        return Error;
    if (!Overlapped)
        return HttpControlSync(Queue, IOCTL_HTTP_CANCEL_REQUEST, &Id, sizeof(Id), NULL, 0, NULL);
    if (!DeviceIoControl(Queue, IOCTL_HTTP_CANCEL_REQUEST, &Id, sizeof(Id),
                         NULL, 0, &Bytes, Overlapped))
        return GetLastError();
    return ERROR_SUCCESS;
}

ULONG WINAPI
HttpAddUrl(HANDLE Queue, PCWSTR Url, PVOID Reserved)
{
    if (Reserved)
        return ERROR_INVALID_PARAMETER;
    return HttpLoopbackUrl(Queue, Url, IOCTL_HTTP_LISTEN);
}

ULONG WINAPI
HttpRemoveUrl(HANDLE Queue, PCWSTR Url)
{
    return HttpLoopbackUrl(Queue, Url, IOCTL_HTTP_UNLISTEN);
}

static ULONG
HttpResponseHeaders(HTTP_REPLY *Reply, size_t *Length, const HTTP_RESPONSE_HEADERS *Headers, ULONG Body, BOOL NoBody)
{
    static const char *const Names[] = {
        "Cache-Control", NULL, "Date", NULL, "Pragma", NULL, NULL, NULL, "Via", "Warning",
        "Allow", NULL, "Content-Type", "Content-Encoding", "Content-Language", "Content-Location",
        "Content-MD5", "Content-Range", "Expires", "Last-Modified", "Accept-Ranges", "Age", "ETag",
        "Location", "Proxy-Authenticate", "Retry-After", "Server", "Set-Cookie", "Vary", "WWW-Authenticate"
    };
    ULONG Index, Byte;
    SIZE_T NameLength;

    C_ASSERT(ARRAYSIZE(Names) == HttpHeaderResponseMaximum);
    for (Index = 0; Index < ARRAYSIZE(Names); Index++)
    {
        const HTTP_KNOWN_HEADER *Header = &Headers->KnownHeaders[Index];
        USHORT Size = Header->RawValueLength;
        if (!Size)
            continue;
        if (!Header->pRawValue)
            return ERROR_INVALID_PARAMETER;
        if (Index == HttpHeaderContentLength)
        {
            ULONG Value = 0;
            if (NoBody || Size > 10)
                return ERROR_INVALID_PARAMETER;
            for (Byte = 0; Byte < Size; Byte++)
            {
                ULONG Digit = (UCHAR)Header->pRawValue[Byte] - '0';
                if (Digit > 9 || Value > (HTTP_MAX_REPLY - Digit) / 10)
                    return ERROR_INVALID_PARAMETER;
                Value = Value * 10 + Digit;
            }
            if (Value != Body)
                return ERROR_INVALID_PARAMETER;
            continue;
        }
        if (!Names[Index])
            return ERROR_NOT_SUPPORTED;
        NameLength = strlen(Names[Index]);
        if (NameLength + Size + 4 > sizeof(Reply->Data) - *Length)
            return ERROR_INSUFFICIENT_BUFFER;
        CopyMemory(Reply->Data + *Length, Names[Index], NameLength);
        *Length += NameLength;
        CopyMemory(Reply->Data + *Length, ": ", 2);
        *Length += 2;
        CopyMemory(Reply->Data + *Length, Header->pRawValue, Size);
        for (Byte = 0; Byte < Size; Byte++)
        {
            UCHAR Ch = Reply->Data[*Length + Byte];
            if ((Ch < 32 && Ch != '\t') || Ch == 127)
                return ERROR_INVALID_PARAMETER;
        }
        *Length += Size;
        CopyMemory(Reply->Data + *Length, "\r\n", 2);
        *Length += 2;
    }
    return ERROR_SUCCESS;
}

static ULONG
HttpMemoryChunks(HTTP_DATA_CHUNK *Chunks, const HTTP_DATA_CHUNK *Source, USHORT Count, ULONG *Body)
{
    ULONG Index;

    *Body = 0;
    if (Count && !Source)
        return ERROR_INVALID_PARAMETER;
    if (Count > 16)
        return ERROR_NOT_SUPPORTED;
    if (Count)
        CopyMemory(Chunks, Source, Count * sizeof(*Chunks));
    for (Index = 0; Index < Count; Index++)
    {
        if (Chunks[Index].DataChunkType != HttpDataChunkFromMemory)
            return ERROR_NOT_SUPPORTED;
        if (Chunks[Index].FromMemory.BufferLength && !Chunks[Index].FromMemory.pBuffer)
            return ERROR_INVALID_PARAMETER;
        if (Chunks[Index].FromMemory.BufferLength > HTTP_MAX_REPLY - *Body)
            return ERROR_INSUFFICIENT_BUFFER;
        *Body += Chunks[Index].FromMemory.BufferLength;
    }
    return ERROR_SUCCESS;
}

static ULONG
HttpSendChunks(HANDLE Queue, ULONG Code, HTTP_REPLY *Reply, SIZE_T Length,
               const HTTP_DATA_CHUNK *Chunks, USHORT Count, ULONG *Returned)
{
    ULONG Index, Error;
    for (Index = 0; Index < Count; Index++)
    {
        ULONG Size = Chunks[Index].FromMemory.BufferLength;
        if (Size)
            CopyMemory(Reply->Data + Length, Chunks[Index].FromMemory.pBuffer, Size);
        Length += Size;
    }
    Error = HttpControlInput(Queue, Code, Reply, FIELD_OFFSET(HTTP_REPLY, Data) + (ULONG)Length);
    if (!Error && Returned)
        *Returned = (ULONG)Length;
    return Error;
}

ULONG WINAPI
HttpSendResponseEntityBody(HANDLE Queue, HTTP_REQUEST_ID Id, ULONG Flags, USHORT Count,
                           HTTP_DATA_CHUNK *Source, ULONG *Returned, PVOID Reserved,
                           ULONG ReservedSize, OVERLAPPED *Overlapped, HTTP_LOG_DATA *Log)
{
    HTTP_DATA_CHUNK Chunks[16];
    HTTP_REPLY *Reply;
    ULONG Error, Body;
    BOOL More = Flags == HTTP_SEND_RESPONSE_FLAG_MORE_DATA;

    if (!Id || Reserved || ReservedSize)
        return ERROR_INVALID_PARAMETER;
    if ((Flags && !More && Flags != HTTP_SEND_RESPONSE_FLAG_DISCONNECT) || Overlapped || Log)
        return ERROR_NOT_SUPPORTED;
    Error = HttpMemoryChunks(Chunks, Source, Count, &Body);
    if (Error)
        return Error;
    if (!Body && More)
        return ERROR_INVALID_PARAMETER;
    Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    if (Error)
        return Error;
    Reply = HeapAlloc(GetProcessHeap(), 0, sizeof(*Reply));
    if (!Reply)
        return ERROR_NOT_ENOUGH_MEMORY;
    Reply->RequestId = Id;
    Error = HttpSendChunks(Queue, More ? IOCTL_HTTP_ENTITY_MORE : IOCTL_HTTP_ENTITY_END,
                           Reply, 0, Chunks, Count, Returned);
    HeapFree(GetProcessHeap(), 0, Reply);
    return Error;
}

ULONG WINAPI
HttpSendHttpResponse(HANDLE Queue, HTTP_REQUEST_ID Id, ULONG Flags, HTTP_RESPONSE *Response,
                     HTTP_CACHE_POLICY *Cache, ULONG *Returned, PVOID Reserved, ULONG ReservedSize,
                     OVERLAPPED *Overlapped, HTTP_LOG_DATA *Log)
{
    HTTP_REPLY *Reply;
    HTTP_RESPONSE_V1 *Base;
    ULONG Error, Body = 0, Index;
    size_t Length;
    HTTP_DATA_CHUNK Chunks[16];
    USHORT Count;
    BOOL NoBody, More = Flags == HTTP_SEND_RESPONSE_FLAG_MORE_DATA;
    HRESULT Result;

    if (!Id || !Response || Reserved || ReservedSize)
        return ERROR_INVALID_PARAMETER;
    Base = &Response->s;
    Count = Base->EntityChunkCount;
    if ((Flags && !More && Flags != HTTP_SEND_RESPONSE_FLAG_DISCONNECT) ||
        Cache || Overlapped || Log || Base->Flags ||
        Base->Headers.UnknownHeaderCount || Base->Headers.TrailerCount)
        return ERROR_NOT_SUPPORTED;
    if (Base->StatusCode < 200 || Base->StatusCode > 599 ||
        Base->ReasonLength > 128 || (Base->ReasonLength && !Base->pReason))
        return ERROR_INVALID_PARAMETER;
    for (Index = 0; Index < Base->ReasonLength; Index++)
        if (Base->pReason[Index] < 32 || Base->pReason[Index] > 126)
            return ERROR_INVALID_PARAMETER;
    NoBody = Base->StatusCode == 204 || Base->StatusCode == 304;
    if (NoBody && (Count || More))
        return ERROR_INVALID_PARAMETER;
    if (More && Base->Headers.KnownHeaders[HttpHeaderContentLength].RawValueLength)
        return ERROR_NOT_SUPPORTED;
    Error = HttpMemoryChunks(Chunks, Base->pEntityChunks, Count, &Body);
    if (Error)
        return Error;
    Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    if (Error)
        return Error;
    Reply = HeapAlloc(GetProcessHeap(), 0, sizeof(*Reply));
    if (!Reply)
        return ERROR_NOT_ENOUGH_MEMORY;
    Reply->RequestId = Id;
    Result = StringCbPrintfA(Reply->Data, sizeof(Reply->Data),
                             "HTTP/1.1 %u %.*s\r\nConnection: close\r\n",
                             Base->StatusCode, Base->ReasonLength,
                             Base->ReasonLength ? Base->pReason : "");
    if (FAILED(Result) || FAILED(StringCbLengthA(Reply->Data, sizeof(Reply->Data), &Length)))
        Error = ERROR_INSUFFICIENT_BUFFER;
    else
        Error = HttpResponseHeaders(Reply, &Length, &Base->Headers, Body, NoBody);
    if (!Error)
    {
        if (Length >= sizeof(Reply->Data) ||
            FAILED(StringCbPrintfA(Reply->Data + Length, sizeof(Reply->Data) - Length,
                                   (NoBody || More) ? "\r\n" : "Content-Length: %lu\r\n\r\n", Body)) ||
            FAILED(StringCbLengthA(Reply->Data, sizeof(Reply->Data), &Length)) ||
            Body > sizeof(Reply->Data) - Length)
            Error = ERROR_INSUFFICIENT_BUFFER;
    }
    if (!Error)
        Error = HttpSendChunks(Queue, More ? IOCTL_HTTP_REPLY_MORE : IOCTL_HTTP_REPLY,
                               Reply, Length, Chunks, Count, Returned);
    HeapFree(GetProcessHeap(), 0, Reply);
    return Error;
}

ULONG WINAPI
HttpQueryRequestQueueProperty(HANDLE Queue, HTTP_SERVER_PROPERTY Property, void *Value,
                              ULONG Length, ULONG Reserved1, ULONG *Returned, void *Reserved2)
{
    HTTP_STATE_INFO State = {0};
    DWORD Bytes, Error;
    if (Reserved1 || Reserved2 || (!Value && Length))
        return ERROR_INVALID_PARAMETER;
    if (Property != HttpServerStateProperty)
        return ERROR_NOT_SUPPORTED;
    Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    if (Error)
        return Error;
    if (Returned)
        *Returned = sizeof(State);
    if (Length < sizeof(State))
        return ERROR_MORE_DATA;
    Error = HttpControlSync(Queue, IOCTL_HTTP_QUERY_STATE, NULL, 0, &State.State,
                            sizeof(State.State), &Bytes);
    if (Error)
        return Error;
    if (Bytes != sizeof(State.State) || (State.State != HttpEnabledStateActive &&
                                        State.State != HttpEnabledStateInactive))
        return ERROR_INVALID_DATA;
    State.Flags.Present = TRUE;
    CopyMemory(Value, &State, sizeof(State));
    return ERROR_SUCCESS;
}

ULONG WINAPI
HttpSetRequestQueueProperty(HANDLE Queue, HTTP_SERVER_PROPERTY Property, void *Value,
                            ULONG Length, ULONG Reserved1, void *Reserved2)
{
    HTTP_STATE_INFO State;
    ULONG Error;
    if (Reserved1 || Reserved2 || !Value)
        return ERROR_INVALID_PARAMETER;
    if (Property != HttpServerStateProperty)
        return ERROR_NOT_SUPPORTED;
    if (Length != sizeof(State))
        return ERROR_INVALID_PARAMETER;
    CopyMemory(&State, Value, sizeof(State));
    if (!State.Flags.Present || (State.State != HttpEnabledStateActive &&
                                 State.State != HttpEnabledStateInactive))
        return ERROR_INVALID_PARAMETER;
    Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    return Error ? Error : HttpControlInput(Queue, IOCTL_HTTP_SET_STATE, &State.State, sizeof(State.State));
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
    ULONG Error, Code;

    if (!Request || Size < sizeof(HTTP_REQUEST_V1))
        return ERROR_INVALID_PARAMETER;
    if (!Overlapped && !Returned)
        return ERROR_INVALID_PARAMETER;
    if ((Flags & ~HTTP_RECEIVE_REQUEST_FLAG_COPY_BODY) || Size > HTTP_QUEUE_MAX_RECEIVE)
        return ERROR_NOT_SUPPORTED;
    Code = Flags ? IOCTL_HTTP_RECEIVE_COPY : IOCTL_HTTP_QUEUE_RECEIVE;
    Error = HttpQueueControl(Queue, IOCTL_HTTP_QUEUE_CHECK);
    if (Error)
        return Error;
    if (!Overlapped)
        return HttpControlSync(Queue, Code, Id ? &Id : NULL, Id ? sizeof(Id) : 0,
                               Request, Size, Returned);
    if (!DeviceIoControl(Queue, Code, Id ? &Id : NULL, Id ? sizeof(Id) : 0,
                         Request, Size, &Bytes, Overlapped))
    {
        Error = GetLastError();
        if (Error == ERROR_MORE_DATA && Returned)
            *Returned = Bytes;
        return Error;
    }
    if (Returned)
        *Returned = Bytes;
    return ERROR_SUCCESS;
}
