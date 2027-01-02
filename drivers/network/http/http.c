/*
 * PROJECT:     LiberNT HTTP Server
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WSK registration and cancel-safe anonymous request queues
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <ntifs.h>
#include <ws2def.h>
#include <wsk.h>
#include <wdmsec.h>
#include <drivers/http/httpqueue.h>
#include <http.h>
#include <ntstrsafe.h>
#include "frame.h"

#define HTTP_TAG 'qptH'
#define HTTP_MAX_WAITERS 16
#define HTTP_MAX_QUEUES 64

typedef struct _HTTP_QUEUE
{
    IO_CSQ Csq;
    KSPIN_LOCK Lock;
    LIST_ENTRY Waiters;
    ULONG Count;
    BOOLEAN Shutdown;
    BOOLEAN Ended;
    volatile LONG Inactive;
    KMUTEX Control;
    HANDLE Thread;
    KEVENT Stop, Started, Ready, Replied, Sent, Completed;
    NTSTATUS Result;
    HTTP_QUEUE_ROUTE Route;
    PIRP Operation;
    ULONGLONG Id;
    ULONG BodyOffset;
    ULONG BodyRemaining;
    ULONG ReplySize;
    ULONG ReplyParts;
    HTTP_UNKNOWN_HEADER Unknown[HTTP_MAX_FIELDS];
    CHAR Data[HTTP_MAX_HEADER_BYTES];
} HTTP_QUEUE;

static WSK_PROVIDER_NPI Provider;
static DECLSPEC_ALIGN(8) LONG64 NextId;
static WSK_REGISTRATION Registration;
static const WSK_CLIENT_DISPATCH ClientDispatch = { MAKE_WSK_VERSION(1, 0), 0, NULL };
static WSK_CLIENT_NPI Client = { NULL, &ClientDispatch };
static UNICODE_STRING Link = RTL_CONSTANT_STRING(HTTP_QUEUE_LINK);
static LONG QueueCount;

static VOID
HttpComplete(PIRP Irp, NTSTATUS Status, ULONG_PTR Bytes)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Bytes;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

static VOID NTAPI
HttpAcquire(PIO_CSQ Csq, PKIRQL Irql)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);
    KeAcquireSpinLock(&Queue->Lock, Irql);
}

static VOID NTAPI
HttpRelease(PIO_CSQ Csq, KIRQL Irql)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);
    KeReleaseSpinLock(&Queue->Lock, Irql);
}

static NTSTATUS NTAPI
HttpInsert(PIO_CSQ Csq, PIRP Irp, PVOID Context)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);

    UNREFERENCED_PARAMETER(Context);
    if (Queue->Shutdown)
        return STATUS_CANCELLED;
    if (Queue->Ended)
        return STATUS_CONNECTION_ABORTED;
    if (Queue->Count >= HTTP_MAX_WAITERS)
        return STATUS_QUOTA_EXCEEDED;
    InsertTailList(&Queue->Waiters, &Irp->Tail.Overlay.ListEntry);
    KeSetEvent(&Queue->Ready, IO_NO_INCREMENT, FALSE);
    Queue->Count++;
    return STATUS_SUCCESS;
}

static VOID NTAPI
HttpRemove(PIO_CSQ Csq, PIRP Irp)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
    Queue->Count--;
    if (!Queue->Count)
        KeClearEvent(&Queue->Ready);
}

static PIRP NTAPI
HttpPeek(PIO_CSQ Csq, PIRP Irp, PVOID Context)
{
    HTTP_QUEUE *Queue = CONTAINING_RECORD(Csq, HTTP_QUEUE, Csq);
    PLIST_ENTRY Next = Irp ? Irp->Tail.Overlay.ListEntry.Flink : Queue->Waiters.Flink;

    UNREFERENCED_PARAMETER(Context);
    if (Next == &Queue->Waiters)
        return NULL;
    return CONTAINING_RECORD(Next, IRP, Tail.Overlay.ListEntry);
}

static VOID NTAPI
HttpCancel(PIO_CSQ Csq, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    HttpComplete(Irp, STATUS_CANCELLED, 0);
}

static VOID
HttpStop(HTTP_QUEUE *Queue)
{
    if (!Queue->Thread)
        return;
    KeSetEvent(&Queue->Stop, IO_NO_INCREMENT, FALSE);
    ZwWaitForSingleObject(Queue->Thread, FALSE, NULL);
    ZwClose(Queue->Thread);
    Queue->Thread = NULL;
}

static VOID
HttpShutdown(HTTP_QUEUE *Queue)
{
    KIRQL Irql;
    PIRP Irp;

    KeWaitForSingleObject(&Queue->Control, Executive, KernelMode, FALSE, NULL);
    KeAcquireSpinLock(&Queue->Lock, &Irql);
    Queue->Shutdown = TRUE;
    KeReleaseSpinLock(&Queue->Lock, Irql);
    HttpStop(Queue);
    KeReleaseMutex(&Queue->Control, FALSE);
    while ((Irp = IoCsqRemoveNextIrp(&Queue->Csq, NULL)) != NULL)
        HttpComplete(Irp, STATUS_CANCELLED, 0);
}

static NTSTATUS NTAPI
HttpIoDone(PDEVICE_OBJECT Device, PIRP Irp, PVOID Context)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent(Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static PIRP
HttpPrepare(HTTP_QUEUE *Queue)
{
    IoReuseIrp(Queue->Operation, STATUS_UNSUCCESSFUL);
    KeClearEvent(&Queue->Completed);
    IoSetCompletionRoutine(Queue->Operation, HttpIoDone, &Queue->Completed, TRUE, TRUE, TRUE);
    return Queue->Operation;
}

static BOOLEAN
HttpWait(HTTP_QUEUE *Queue, PKEVENT Event, ULONG Seconds)
{
    PVOID Objects[] = { Event, &Queue->Stop };
    LARGE_INTEGER Limit;
    Limit.QuadPart = -10000000LL * Seconds;
    return KeWaitForMultipleObjects(2, Objects, WaitAny, Executive, KernelMode,
                                    FALSE, Seconds ? &Limit : NULL, NULL) == STATUS_WAIT_0;
}

static NTSTATUS
HttpFinish(HTTP_QUEUE *Queue, ULONG Seconds)
{
    if (!HttpWait(Queue, &Queue->Completed, Seconds))
    {
        IoCancelIrp(Queue->Operation);
        KeWaitForSingleObject(&Queue->Completed, Executive, KernelMode, FALSE, NULL);
    }
    return Queue->Operation->IoStatus.Status;
}

static VOID
HttpDisconnect(HTTP_QUEUE *Queue, PWSK_SOCKET Socket)
{
    const WSK_PROVIDER_BASIC_DISPATCH *Basic = Socket->Dispatch;
    Basic->WskCloseSocket(Socket, HttpPrepare(Queue));
    KeWaitForSingleObject(&Queue->Completed, Executive, KernelMode, FALSE, NULL);
}

static NTSTATUS
HttpTransfer(HTTP_QUEUE *Queue, PWSK_SOCKET Socket, BOOLEAN Send, ULONG Offset, ULONG Length)
{
    const WSK_PROVIDER_CONNECTION_DISPATCH *Ops = Socket->Dispatch;
    WSK_BUF Buffer;
    NTSTATUS Status;

    Buffer.Mdl = IoAllocateMdl(Queue->Data + Offset, Length, FALSE, FALSE, NULL);
    if (!Buffer.Mdl)
        return STATUS_INSUFFICIENT_RESOURCES;
    MmBuildMdlForNonPagedPool(Buffer.Mdl);
    Buffer.Offset = 0;
    Buffer.Length = Length;
    if (Send)
        Ops->WskSend(Socket, &Buffer, 0, HttpPrepare(Queue));
    else
        Ops->WskReceive(Socket, &Buffer, 0, HttpPrepare(Queue));
    Status = HttpFinish(Queue, 5);
    IoFreeMdl(Buffer.Mdl);
    if (NT_SUCCESS(Status) && (!Queue->Operation->IoStatus.Information ||
        Queue->Operation->IoStatus.Information > Length))
        return STATUS_CONNECTION_DISCONNECTED;
    return Status;
}

static VOID
HttpHeaders(HTTP_QUEUE *Queue, HTTP_FRAME *Frame, HTTP_REQUEST_HEADERS *Headers, PCHAR User)
{
    static PCSTR const Names[HttpHeaderRequestMaximum] =
    {
        "Cache-Control", "Connection", "Date", "Keep-Alive", "Pragma", "Trailer",
        "Transfer-Encoding", "Upgrade", "Via", "Warning", "Allow", "Content-Length",
        "Content-Type", "Content-Encoding", "Content-Language", "Content-Location",
        "Content-MD5", "Content-Range", "Expires", "Last-Modified", "Accept",
        "Accept-Charset", "Accept-Encoding", "Accept-Language", "Authorization",
        "Cookie", "Expect", "From", "Host", "If-Match", "If-Modified-Since",
        "If-None-Match", "If-Range", "If-Unmodified-Since", "Max-Forwards",
        "Proxy-Authorization", "Referer", "Range", "TE", "Translate", "User-Agent"
    };
    ULONG Index, Id;
    ANSI_STRING Name, Known;

    for (Index = 0; Index < Frame->FieldCount; Index++)
    {
        HTTP_FIELD *Field = &Frame->Fields[Index];
        Name.Buffer = Queue->Data + Field->NameOffset;
        Name.MaximumLength = Name.Length = Field->NameLength;
        for (Id = 0; Id < RTL_NUMBER_OF(Names); Id++)
        {
            RtlInitAnsiString(&Known, Names[Id]);
            if (RtlEqualString(&Name, &Known, TRUE))
                break;
        }
        /* A known header seen again (a second Accept or Cookie line) is kept
         * as an unknown header under its own name, so no value is lost and the
         * receive still succeeds. */
        if (Id < HttpHeaderRequestMaximum && !Headers->KnownHeaders[Id].pRawValue)
        {
            HTTP_KNOWN_HEADER *Header = &Headers->KnownHeaders[Id];
            Header->pRawValue = User + Field->ValueOffset;
            Header->RawValueLength = Field->ValueLength;
        }
        else
        {
            HTTP_UNKNOWN_HEADER *Header = &Queue->Unknown[Headers->UnknownHeaderCount++];
            Header->pName = User + Field->NameOffset;
            Header->NameLength = Field->NameLength;
            Header->pRawValue = User + Field->ValueOffset;
            Header->RawValueLength = Field->ValueLength;
        }
    }
}

static HTTP_VERB
HttpMethod(PCSTR Method, const HTTP_FRAME *Frame)
{
    if (Frame->MethodLength == 3)
    {
        if (!Frame->BodyBytes && RtlCompareMemory(Method, "GET", 3) == 3)
            return HttpVerbGET;
        if (RtlCompareMemory(Method, "PUT", 3) == 3)
            return HttpVerbPUT;
    }
    if (Frame->MethodLength == 4 && RtlCompareMemory(Method, "POST", 4) == 4)
        return HttpVerbPOST;
    if (Frame->MethodLength == 6 && RtlCompareMemory(Method, "DELETE", 6) == 6)
        return HttpVerbDELETE;
    if (Frame->MethodLength == 7 && RtlCompareMemory(Method, "OPTIONS", 7) == 7)
        return HttpVerbOPTIONS;
    return HttpVerbInvalid;
}

static VOID
HttpCookUrl(PHTTP_COOKED_URL Url, PWCHAR Output, PCWSTR User, PCSTR Data,
            const HTTP_FRAME *Frame)
{
    SIZE_T Index, PathLength = Frame->TargetLength;
    PCSTR Target = Data + Frame->TargetOffset;

    RtlCopyMemory(Output, L"http://", 7 * sizeof(WCHAR));
    Url->pFullUrl = User;
    Url->pHost = User + 7;
    Url->HostLength = (USHORT)(Frame->HostLength * sizeof(WCHAR));
    for (Index = 0; Index < Frame->HostLength; Index++)
        Output[7 + Index] = Data[Frame->HostOffset + Index];
    Url->pAbsPath = Url->pHost + Frame->HostLength;
    Output += 7 + Frame->HostLength;
    for (Index = 0; Index < Frame->TargetLength; Index++)
    {
        if (Target[Index] == '?' && PathLength == Frame->TargetLength)
            PathLength = Index;
        Output[Index] = Target[Index];
    }
    Output[Index] = UNICODE_NULL;
    Url->AbsPathLength = (USHORT)(PathLength * sizeof(WCHAR));
    Url->FullUrlLength = (USHORT)((7 + Frame->HostLength + Frame->TargetLength) * sizeof(WCHAR));
    if (PathLength < Frame->TargetLength)
    {
        Url->pQueryString = Url->pAbsPath + PathLength;
        Url->QueryStringLength = (USHORT)((Frame->TargetLength - PathLength) * sizeof(WCHAR));
    }
}

static BOOLEAN
HttpDeliver(HTTP_QUEUE *Queue, HTTP_FRAME *Frame, SOCKADDR_IN *Addresses, HTTP_VERB Verb)
{
    HTTP_REQUEST Request;
    HTTP_REQUEST_V1 *Base = &Request.s;
    ULONG Offset = sizeof(Request) + 2 * sizeof(SOCKADDR_IN);
    ULONG UnknownOffset = ALIGN_UP_BY(Offset + (ULONG)Frame->HeaderBytes, sizeof(PVOID));
    ULONG UrlOffset, Size, Copied = 0, Tries;
    ULONGLONG Id = InterlockedIncrement64(&NextId);
    PIRP Irp;
    PCHAR Output, User;
    KIRQL Level;

    /* A receive whose buffer is too small gets ERROR_MORE_DATA, the size it
     * needs and this request's ID, and the request waits for a receive that
     * asks for that ID (or for any request) with a buffer large enough. */
    for (Tries = 0;; Tries++)
    {
        PIO_STACK_LOCATION Stack;
        ULONGLONG Wanted = 0;

        if (Tries >= 4 || !HttpWait(Queue, &Queue->Ready, 5) || Queue->Inactive)
            return FALSE;
        Irp = IoCsqRemoveNextIrp(&Queue->Csq, NULL);
        if (!Irp)
            continue;
        Stack = IoGetCurrentIrpStackLocation(Irp);
        if (Stack->Parameters.DeviceIoControl.InputBufferLength == sizeof(Wanted))
            Wanted = *(ULONGLONG *)Irp->AssociatedIrp.SystemBuffer;
        if (Wanted && Wanted != Id)
        {
            HttpComplete(Irp, STATUS_CONNECTION_INVALID, 0);
            continue;
        }
        RtlZeroMemory(&Request, sizeof(Request));
        User = MmGetMdlVirtualAddress(Irp->MdlAddress);
        HttpHeaders(Queue, Frame, &Base->Headers, User + Offset);
        UrlOffset = UnknownOffset + Base->Headers.UnknownHeaderCount * sizeof(HTTP_UNKNOWN_HEADER);
        Size = UrlOffset + (ULONG)(8 + Frame->HostLength + Frame->TargetLength) * sizeof(WCHAR);
        Output = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
        if (!Output)
        {
            HttpComplete(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
            return FALSE;
        }
        if (MmGetMdlByteCount(Irp->MdlAddress) >= Size)
            break;
        if (MmGetMdlByteCount(Irp->MdlAddress) < sizeof(HTTP_REQUEST_V1))
        {
            HttpComplete(Irp, STATUS_BUFFER_TOO_SMALL, 0);
            continue;
        }
        RtlZeroMemory(Output, sizeof(HTTP_REQUEST_V1));
        ((HTTP_REQUEST_V1 *)Output)->RequestId = Id;
        HttpComplete(Irp, STATUS_BUFFER_OVERFLOW, Size);
    }
    if (Base->Headers.UnknownHeaderCount)
    {
        Base->Headers.pUnknownHeaders = (PHTTP_UNKNOWN_HEADER)(User + UnknownOffset);
        RtlCopyMemory(Output + UnknownOffset, Queue->Unknown, UrlOffset - UnknownOffset);
    }
    HttpCookUrl(&Base->CookedUrl, (PWCHAR)(Output + UrlOffset),
                (PCWSTR)(User + UrlOffset), Queue->Data, Frame);
    if (Frame->BodyBytes &&
        IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.IoControlCode == IOCTL_HTTP_RECEIVE_COPY)
    {
        ULONG ChunkOffset = ALIGN_UP_BY(Size, TYPE_ALIGNMENT(HTTP_DATA_CHUNK));
        ULONG BodyOffset = ChunkOffset + sizeof(HTTP_DATA_CHUNK);
        ULONG Capacity = MmGetMdlByteCount(Irp->MdlAddress);
        if (Capacity > BodyOffset)
        {
            PHTTP_DATA_CHUNK Chunk = (PHTTP_DATA_CHUNK)(Output + ChunkOffset);
            Copied = min(Capacity - BodyOffset, (ULONG)Frame->BodyBytes);
            RtlZeroMemory(Output + Size, BodyOffset - Size);
            Chunk->DataChunkType = HttpDataChunkFromMemory;
            Chunk->FromMemory.pBuffer = User + BodyOffset;
            Chunk->FromMemory.BufferLength = Copied;
            RtlCopyMemory(Output + BodyOffset, Queue->Data + Frame->HeaderBytes, Copied);
            Base->EntityChunkCount = 1;
            Base->pEntityChunks = (PHTTP_DATA_CHUNK)(User + ChunkOffset);
            Size = BodyOffset + Copied;
        }
    }
    User += sizeof(Request);
    Base->Address.pLocalAddress = (PSOCKADDR)User;
    Base->Address.pRemoteAddress = (PSOCKADDR)(User + sizeof(SOCKADDR_IN));
    User += 2 * sizeof(SOCKADDR_IN);
    Base->ConnectionId = Base->RawConnectionId = Base->RequestId = Id;
    Base->Version.MajorVersion = Base->Version.MinorVersion = 1;
    Base->Verb = Verb;
    Base->UrlContext = Queue->Route.Context;
    Base->BytesReceived = Frame->HeaderBytes + Frame->BodyBytes;
    if (Frame->BodyBytes > Copied)
        Base->Flags |= HTTP_REQUEST_FLAG_MORE_ENTITY_BODY_EXISTS;
    Base->RawUrlLength = (USHORT)Frame->TargetLength;
    Base->pRawUrl = User + Frame->TargetOffset;
    RtlCopyMemory(Output, &Request, sizeof(Request));
    RtlCopyMemory(Output + sizeof(Request), Addresses, 2 * sizeof(SOCKADDR_IN));
    RtlZeroMemory(Output + Offset + Frame->HeaderBytes, UnknownOffset - Offset - Frame->HeaderBytes);
    RtlCopyMemory(Output + Offset, Queue->Data, Frame->HeaderBytes);
    KeAcquireSpinLock(&Queue->Lock, &Level);
    KeClearEvent(&Queue->Replied);
    Queue->ReplyParts = 0;
    Queue->BodyOffset = (ULONG)Frame->HeaderBytes + Copied;
    Queue->BodyRemaining = (ULONG)Frame->BodyBytes - Copied;
    Queue->Id = Base->RequestId;
    KeReleaseSpinLock(&Queue->Lock, Level);
    HttpComplete(Irp, STATUS_SUCCESS, Size);
    return TRUE;
}

static VOID
HttpServe(HTTP_QUEUE *Queue, PWSK_SOCKET Socket, SOCKADDR_IN *Addresses, PCSTR Host, SIZE_T HostLength)
{
    HTTP_FRAME Frame;
    ULONG Used = 0;
    KIRQL Level;
    ULONG Reads = 0;
    ULONGLONG Started = KeQueryInterruptTime();
    HTTP_PARSE_STATUS Parsed;
    HTTP_VERB Verb;
    BOOLEAN More;
    do
    {
        if (++Reads > 32 || KeQueryInterruptTime() - Started >= 100000000ULL ||
            Used == sizeof(Queue->Data) ||
            !NT_SUCCESS(HttpTransfer(Queue, Socket, FALSE, Used, sizeof(Queue->Data) - Used)))
            return;
        Used += (ULONG)Queue->Operation->IoStatus.Information;
        Parsed = HttpParseFrame(Queue->Data, Used, &Frame);
    } while (Parsed == HttpParseIncomplete);
    if (Parsed != HttpParseComplete || Frame.HeaderBytes + Frame.BodyBytes != Used)
        return;
    Verb = HttpMethod(Queue->Data, &Frame);
    if (Verb == HttpVerbInvalid ||
        Queue->Data[Frame.TargetOffset + Frame.TargetLength + 8] != '1' ||
        Frame.HostLength != HostLength ||
        RtlCompareMemory(Queue->Data + Frame.HostOffset, Host, HostLength) != HostLength ||
        !HttpRouteMatches(Queue->Route.Path, Queue->Route.PathLength,
                          Queue->Data + Frame.TargetOffset, Frame.TargetLength))
        return;
    if (Queue->Inactive)
    {
        static const CHAR Unavailable[] = "HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        RtlCopyMemory(Queue->Data, Unavailable, sizeof(Unavailable) - 1);
        HttpTransfer(Queue, Socket, TRUE, 0, sizeof(Unavailable) - 1);
        return;
    }
    if (!HttpDeliver(Queue, &Frame, Addresses, Verb))
        return;
    do
    {
        HttpWait(Queue, &Queue->Replied, 10);
        KeAcquireSpinLock(&Queue->Lock, &Level);
        if (!KeReadStateEvent(&Queue->Replied) || !Queue->ReplySize)
        {
            Queue->Id = 0;
            KeReleaseSpinLock(&Queue->Lock, Level);
            return;
        }
        KeClearEvent(&Queue->Replied);
        More = Queue->Id != 0;
        KeReleaseSpinLock(&Queue->Lock, Level);
        Queue->Result = HttpTransfer(Queue, Socket, TRUE, 0, Queue->ReplySize);
        if (NT_SUCCESS(Queue->Result) && Queue->Operation->IoStatus.Information != Queue->ReplySize)
            Queue->Result = STATUS_DEVICE_DATA_ERROR;
        if (!NT_SUCCESS(Queue->Result))
        {
            KeAcquireSpinLock(&Queue->Lock, &Level);
            Queue->Id = 0;
            KeReleaseSpinLock(&Queue->Lock, Level);
            More = FALSE;
        }
        KeSetEvent(&Queue->Sent, IO_NO_INCREMENT, FALSE);
    } while (More);
}

static VOID NTAPI
HttpWorker(PVOID Context)
{
    HTTP_QUEUE *Queue = Context;
    SOCKADDR_IN Addresses[2] = {0};
    PWSK_SOCKET Listener = NULL, Socket;
    const WSK_PROVIDER_LISTEN_DISPATCH *Ops = NULL;
    NTSTATUS Status = STATUS_INSUFFICIENT_RESOURCES;
    CHAR Host[24];
    SIZE_T HostLength = 0;
    BOOLEAN Accepting;
    KIRQL Level;
    PIRP Irp;

    Addresses[0].sin_family = AF_INET;
    Addresses[0].sin_port = RtlUshortByteSwap((USHORT)Queue->Route.Port);
    Addresses[0].sin_addr.s_addr = RtlUlongByteSwap(0x7f000001);
    Queue->Operation = IoAllocateIrp(1, FALSE);
    if (Queue->Operation)
    {
        Provider.Dispatch->WskSocket(Provider.Client, AF_INET, SOCK_STREAM, IPPROTO_TCP,
                                     WSK_FLAG_LISTEN_SOCKET, NULL, NULL, NULL, NULL, NULL,
                                     HttpPrepare(Queue));
        Status = HttpFinish(Queue, 5);
        if (NT_SUCCESS(Status))
        {
            Listener = (PWSK_SOCKET)Queue->Operation->IoStatus.Information;
            Ops = Listener->Dispatch;
            Ops->WskBind(Listener, (PSOCKADDR)Addresses, 0, HttpPrepare(Queue));
            Status = HttpFinish(Queue, 5);
        }
    }
    if (NT_SUCCESS(Status))
        Status = RtlStringCbPrintfA(Host, sizeof(Host), "127.0.0.1:%lu", Queue->Route.Port);
    if (NT_SUCCESS(Status))
        Status = RtlStringCbLengthA(Host, sizeof(Host), &HostLength);
    Queue->Result = Status;
    Accepting = NT_SUCCESS(Status);
    KeSetEvent(&Queue->Started, IO_NO_INCREMENT, FALSE);
    while (NT_SUCCESS(Status) && !KeReadStateEvent(&Queue->Stop))
    {
        RtlZeroMemory(Addresses, sizeof(Addresses));
        Ops->WskAccept(Listener, 0, NULL, NULL, (PSOCKADDR)Addresses,
                       (PSOCKADDR)&Addresses[1], HttpPrepare(Queue));
        Status = HttpFinish(Queue, 0);
        if (!NT_SUCCESS(Status))
            break;
        Socket = (PWSK_SOCKET)Queue->Operation->IoStatus.Information;
        if (Addresses[1].sin_family == AF_INET &&
            Addresses[1].sin_addr.s_addr == RtlUlongByteSwap(0x7f000001))
            HttpServe(Queue, Socket, Addresses, Host, HostLength);
        HttpDisconnect(Queue, Socket);
    }
    if (Accepting && !KeReadStateEvent(&Queue->Stop))
    {
        /* The listener failed on its own: say so to the receives waiting and
         * to those that come, and let the next listen start again. */
        KeAcquireSpinLock(&Queue->Lock, &Level);
        Queue->Ended = TRUE;
        KeReleaseSpinLock(&Queue->Lock, Level);
        while ((Irp = IoCsqRemoveNextIrp(&Queue->Csq, NULL)) != NULL)
            HttpComplete(Irp, STATUS_CONNECTION_ABORTED, 0);
    }
    if (Listener)
        HttpDisconnect(Queue, Listener);
    if (Queue->Operation)
        IoFreeIrp(Queue->Operation);
    PsTerminateSystemThread(Status);
}

static NTSTATUS
HttpControl(HTTP_QUEUE *Queue, ULONG Code, PVOID Buffer, ULONG Size)
{
    OBJECT_ATTRIBUTES Attributes;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    HTTP_REPLY *Reply = Buffer;
    HTTP_QUEUE_ROUTE LocalRoute = {0};
    HTTP_QUEUE_ROUTE *Route = &LocalRoute;
    KIRQL Level;

    KeWaitForSingleObject(&Queue->Control, Executive, KernelMode, FALSE, NULL);
    if (Queue->Shutdown)
        Status = STATUS_CANCELLED;
    else if (Code == IOCTL_HTTP_CANCEL_REQUEST)
    {
        if (Size == sizeof(ULONGLONG) && *(ULONGLONG *)Buffer)
        {
            KeAcquireSpinLock(&Queue->Lock, &Level);
            if (*(ULONGLONG *)Buffer == Queue->Id)
            {
                Queue->Id = 0;
                Queue->ReplySize = 0;
                KeSetEvent(&Queue->Replied, IO_NO_INCREMENT, FALSE);
                Status = STATUS_SUCCESS;
            }
            KeReleaseSpinLock(&Queue->Lock, Level);
        }
    }
    else if (Code == IOCTL_HTTP_REPLY || Code == IOCTL_HTTP_REPLY_MORE ||
             Code == IOCTL_HTTP_ENTITY_MORE || Code == IOCTL_HTTP_ENTITY_END)
    {
        BOOLEAN Entity = Code == IOCTL_HTTP_ENTITY_MORE || Code == IOCTL_HTTP_ENTITY_END;
        BOOLEAN More = Code == IOCTL_HTTP_REPLY_MORE || Code == IOCTL_HTTP_ENTITY_MORE;
        if ((Size > FIELD_OFFSET(HTTP_REPLY, Data) ||
             (Code == IOCTL_HTTP_ENTITY_END && Size == FIELD_OFFSET(HTTP_REPLY, Data))) &&
            Size <= sizeof(*Reply) && Reply->RequestId)
        {
            BOOLEAN Wait = FALSE;
            KeAcquireSpinLock(&Queue->Lock, &Level);
            if (Reply->RequestId == Queue->Id && Entity == (Queue->ReplyParts != 0) &&
                (!More || !Queue->BodyRemaining))
            {
                if (More && Queue->ReplyParts >= 63)
                    Status = STATUS_QUOTA_EXCEEDED;
                else
                {
                    if (!More)
                        Queue->Id = 0;
                    Queue->ReplyParts++;
                    Queue->ReplySize = Size - FIELD_OFFSET(HTTP_REPLY, Data);
                    Wait = Queue->ReplySize != 0;
                    if (Wait)
                        RtlCopyMemory(Queue->Data, Reply->Data, Queue->ReplySize);
                    KeSetEvent(&Queue->Replied, IO_NO_INCREMENT, FALSE);
                    Status = STATUS_SUCCESS;
                }
            }
            KeReleaseSpinLock(&Queue->Lock, Level);
            if (Wait)
            {
                KeWaitForSingleObject(&Queue->Sent, Executive, KernelMode, FALSE, NULL);
                Status = Queue->Result;
            }
        }
    }
    else if (Size == sizeof(*Route) || Size == FIELD_OFFSET(HTTP_QUEUE_ROUTE, PathLength))
    {
        RtlCopyMemory(Route, Buffer, Size);
        if (Route->PathLength > sizeof(Route->Path) ||
            !HttpRouteMatches(Route->Path, Route->PathLength, Route->Path, Route->PathLength))
        {
            KeReleaseMutex(&Queue->Control, FALSE);
            return STATUS_INVALID_PARAMETER;
        }
        Route->Process = Route->Group ? HandleToUlong(PsGetCurrentProcessId()) : 0;
        if (Code == IOCTL_HTTP_UNLISTEN)
        {
            Status = STATUS_OBJECT_NAME_NOT_FOUND;
            if (Queue->Thread && Route->Port == Queue->Route.Port &&
                Route->PathLength == Queue->Route.PathLength &&
                RtlCompareMemory(Route->Path, Queue->Route.Path, Route->PathLength) == Route->PathLength &&
                Route->Group == Queue->Route.Group && Route->Process == Queue->Route.Process)
            {
                HttpStop(Queue);
                Status = STATUS_SUCCESS;
            }
        }
        else if (Queue->Thread && !Queue->Ended)
            Status = STATUS_OBJECT_NAME_COLLISION;
        else if (Route->Port >= 1024 && Route->Port <= 65535)
        {
            HttpStop(Queue);
            KeAcquireSpinLock(&Queue->Lock, &Level);
            Queue->Ended = FALSE;
            KeReleaseSpinLock(&Queue->Lock, Level);
            Queue->Route = *Route;
            KeClearEvent(&Queue->Stop);
            InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
            Status = PsCreateSystemThread(&Queue->Thread, SYNCHRONIZE, &Attributes,
                                          NULL, NULL, HttpWorker, Queue);
            if (NT_SUCCESS(Status))
            {
                KeWaitForSingleObject(&Queue->Started, Executive, KernelMode, FALSE, NULL);
                Status = Queue->Result;
                if (!NT_SUCCESS(Status))
                    HttpStop(Queue);
            }
        }
    }
    KeReleaseMutex(&Queue->Control, FALSE);
    return Status;
}

static NTSTATUS
HttpOpen(PFILE_OBJECT File)
{
    HTTP_QUEUE *Queue;
    NTSTATUS Status = STATUS_QUOTA_EXCEEDED;

    if (File->FileName.Length)
        return STATUS_OBJECT_NAME_INVALID;
    if (InterlockedIncrement(&QueueCount) <= HTTP_MAX_QUEUES)
    {
        Queue = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Queue), HTTP_TAG);
        Status = STATUS_INSUFFICIENT_RESOURCES;
        if (Queue)
        {
            RtlZeroMemory(Queue, sizeof(*Queue));
            KeInitializeSpinLock(&Queue->Lock);
            KeInitializeMutex(&Queue->Control, 0);
            KeInitializeEvent(&Queue->Stop, NotificationEvent, FALSE);
            KeInitializeEvent(&Queue->Ready, NotificationEvent, FALSE);
            KeInitializeEvent(&Queue->Started, SynchronizationEvent, FALSE);
            KeInitializeEvent(&Queue->Replied, NotificationEvent, FALSE);
            KeInitializeEvent(&Queue->Sent, SynchronizationEvent, FALSE);
            KeInitializeEvent(&Queue->Completed, NotificationEvent, FALSE);
            InitializeListHead(&Queue->Waiters);
            Status = IoCsqInitializeEx(&Queue->Csq, HttpInsert, HttpRemove, HttpPeek,
                                       HttpAcquire, HttpRelease, HttpCancel);
            if (NT_SUCCESS(Status))
            {
                File->FsContext = Queue;
                return STATUS_SUCCESS;
            }
            ExFreePoolWithTag(Queue, HTTP_TAG);
        }
    }
    InterlockedDecrement(&QueueCount);
    return Status;
}

static NTSTATUS
HttpReadEntity(HTTP_QUEUE *Queue, PVOID Buffer, ULONG InputLength, ULONG Length, ULONG_PTR *Bytes)
{
    KIRQL Level;
    NTSTATUS Status;
    ULONG Count;
    ULONGLONG Id;

    if (InputLength != sizeof(Id) || !Length || Length > HTTP_QUEUE_MAX_RECEIVE)
        return STATUS_INVALID_PARAMETER;
    Id = *(ULONGLONG *)Buffer;
    KeAcquireSpinLock(&Queue->Lock, &Level);
    if (Queue->Shutdown)
        Status = STATUS_CANCELLED;
    else if (!Id || Id != Queue->Id)
        Status = STATUS_INVALID_PARAMETER;
    else if (!Queue->BodyRemaining)
        Status = STATUS_END_OF_FILE;
    else
    {
        Count = min(Length, Queue->BodyRemaining);
        RtlCopyMemory(Buffer, Queue->Data + Queue->BodyOffset, Count);
        Queue->BodyOffset += Count;
        Queue->BodyRemaining -= Count;
        *Bytes = Count;
        Status = STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&Queue->Lock, Level);
    return Status;
}

static NTSTATUS NTAPI
HttpDispatch(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT File = Stack->FileObject;
    HTTP_QUEUE *Queue = File->FsContext;
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR Bytes = 0;
    ULONG Length;

    UNREFERENCED_PARAMETER(Device);
    if (Stack->MajorFunction == IRP_MJ_CREATE)
        Status = HttpOpen(File);
    else if (!Queue)
        Status = STATUS_INVALID_HANDLE;
    else if (Stack->MajorFunction == IRP_MJ_CLEANUP)
    {
        HttpShutdown(Queue);
        Status = STATUS_SUCCESS;
    }
    else if (Stack->MajorFunction == IRP_MJ_CLOSE)
    {
        File->FsContext = NULL;
        ExFreePoolWithTag(Queue, HTTP_TAG);
        InterlockedDecrement(&QueueCount);
        Status = STATUS_SUCCESS;
    }
    else if (Stack->MajorFunction == IRP_MJ_DEVICE_CONTROL)
    {
        Length = Stack->Parameters.DeviceIoControl.OutputBufferLength;
        switch (Stack->Parameters.DeviceIoControl.IoControlCode)
        {
            case IOCTL_HTTP_QUERY_STATE:
                if (Queue->Shutdown)
                    Status = STATUS_CANCELLED;
                else if (Length < sizeof(ULONG))
                    Status = STATUS_BUFFER_TOO_SMALL;
                else
                {
                    *(PULONG)Irp->AssociatedIrp.SystemBuffer = Queue->Inactive;
                    Bytes = sizeof(ULONG);
                    Status = STATUS_SUCCESS;
                }
                break;

            case IOCTL_HTTP_SET_STATE:
                if (Queue->Shutdown)
                    Status = STATUS_CANCELLED;
                else if (Stack->Parameters.DeviceIoControl.InputBufferLength != sizeof(ULONG) ||
                         *(PULONG)Irp->AssociatedIrp.SystemBuffer > HttpEnabledStateInactive)
                    Status = STATUS_INVALID_PARAMETER;
                else
                {
                    InterlockedExchange(&Queue->Inactive, *(PLONG)Irp->AssociatedIrp.SystemBuffer);
                    Status = STATUS_SUCCESS;
                }
                break;

            case IOCTL_HTTP_QUEUE_CHECK:
                if (Length < sizeof(ULONG))
                    Status = STATUS_BUFFER_TOO_SMALL;
                else
                {
                    *(PULONG)Irp->AssociatedIrp.SystemBuffer = HTTP_QUEUE_SIGNATURE;
                    Bytes = sizeof(ULONG);
                    Status = STATUS_SUCCESS;
                }
                break;

            case IOCTL_HTTP_QUEUE_SHUTDOWN:
                HttpShutdown(Queue);
                Status = STATUS_SUCCESS;
                break;

            case IOCTL_HTTP_LISTEN:
            case IOCTL_HTTP_UNLISTEN:
            case IOCTL_HTTP_CANCEL_REQUEST:
            case IOCTL_HTTP_REPLY:
            case IOCTL_HTTP_REPLY_MORE:
            case IOCTL_HTTP_ENTITY_MORE:
            case IOCTL_HTTP_ENTITY_END:
                Status = HttpControl(Queue, Stack->Parameters.DeviceIoControl.IoControlCode,
                                     Irp->AssociatedIrp.SystemBuffer,
                                     Stack->Parameters.DeviceIoControl.InputBufferLength);
                break;

            case IOCTL_HTTP_READ_ENTITY:
                Status = HttpReadEntity(Queue, Irp->AssociatedIrp.SystemBuffer,
                                        Stack->Parameters.DeviceIoControl.InputBufferLength, Length, &Bytes);
                break;

            case IOCTL_HTTP_QUEUE_RECEIVE:
            case IOCTL_HTTP_RECEIVE_COPY:
#ifdef _WIN64
                if (IoIs32bitProcess(Irp))
                {
                    Status = STATUS_NOT_SUPPORTED;
                    break;
                }
#endif
                if (!Length || Length > HTTP_QUEUE_MAX_RECEIVE || !Irp->MdlAddress)
                {
                    Status = STATUS_INVALID_PARAMETER;
                    break;
                }
                Status = IoCsqInsertIrpEx(&Queue->Csq, Irp, NULL, NULL);
                if (!NT_SUCCESS(Status))
                    HttpComplete(Irp, Status, 0);
                return STATUS_PENDING;
        }
    }
    HttpComplete(Irp, Status, Bytes);
    return Status;
}

static VOID NTAPI
HttpUnload(PDRIVER_OBJECT Driver)
{
    IoDeleteSymbolicLink(&Link);
    IoDeleteDevice(Driver->DeviceObject);
    WskReleaseProviderNPI(&Registration);
    WskDeregister(&Registration);
}

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(HTTP_QUEUE_DEVICE);
    PDEVICE_OBJECT Device;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);
    Status = WskRegister(&Client, &Registration);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = WskCaptureProviderNPI(&Registration, WSK_NO_WAIT, &Provider);
    if (!NT_SUCCESS(Status))
    {
        WskDeregister(&Registration);
        return Status;
    }
    Status = IoCreateDeviceSecure(Driver, 0, &Name, FILE_DEVICE_NETWORK, FILE_DEVICE_SECURE_OPEN,
                                  FALSE, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL, NULL, &Device);
    if (NT_SUCCESS(Status))
    {
        Driver->MajorFunction[IRP_MJ_CREATE] = HttpDispatch;
        Driver->MajorFunction[IRP_MJ_CLEANUP] = HttpDispatch;
        Driver->MajorFunction[IRP_MJ_CLOSE] = HttpDispatch;
        Driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = HttpDispatch;
        Driver->DriverUnload = HttpUnload;
        Status = IoCreateSymbolicLink(&Link, &Name);
        if (NT_SUCCESS(Status))
        {
            Device->Flags &= ~DO_DEVICE_INITIALIZING;
            return STATUS_SUCCESS;
        }
        IoDeleteDevice(Device);
    }
    WskReleaseProviderNPI(&Registration);
    WskDeregister(&Registration);
    return Status;
}
