/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     LGPL-2.1+ (https://spdx.org/licenses/LGPL-2.1+)
 * PURPOSE:     Test for the transport addresses AFD takes from a request
 * COPYRIGHT:   Copyright 2026 LeewayHertz Open Software
 */

#include "precomp.h"

#include <tdiunix.h>

/* The shortest transport address there is: one entry that carries no address at all */
#define SHORTEST_ADDRESS_LENGTH \
    (FIELD_OFFSET(TRANSPORT_ADDRESS, Address) + FIELD_OFFSET(TA_ADDRESS, Address))

static
NTSTATUS
SendDatagramToRawAddress(
    _In_ HANDLE SocketHandle,
    _In_reads_bytes_(AddressLength) const void *Address,
    _In_ ULONG AddressLength)
{
    NTSTATUS Status;
    IO_STATUS_BLOCK IoStatus;
    HANDLE Event;
    AFD_SEND_INFO_UDP SendInfo;
    AFD_WSABUF AfdBuffer;
    CHAR Payload[4] = "abc";

    Status = NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    AfdBuffer.buf = Payload;
    AfdBuffer.len = sizeof(Payload);
    RtlZeroMemory(&SendInfo, sizeof(SendInfo));
    SendInfo.BufferArray = &AfdBuffer;
    SendInfo.BufferCount = 1;
    SendInfo.TdiConnection.RemoteAddress = (PVOID)Address;
    SendInfo.TdiConnection.RemoteAddressLength = AddressLength;

    Status = NtDeviceIoControlFile(SocketHandle,
                                   Event,
                                   NULL,
                                   NULL,
                                   &IoStatus,
                                   IOCTL_AFD_SEND_DATAGRAM,
                                   &SendInfo,
                                   sizeof(SendInfo),
                                   NULL,
                                   0);
    if (Status == STATUS_PENDING)
    {
        NtWaitForSingleObject(Event, FALSE, NULL);
        Status = IoStatus.Status;
    }

    NtClose(Event);
    return Status;
}

static
NTSTATUS
BindRawAddress(
    _In_ HANDLE SocketHandle,
    _In_reads_bytes_(AddressLength) const void *Address,
    _In_ ULONG AddressLength)
{
    NTSTATUS Status;
    IO_STATUS_BLOCK IoStatus;
    HANDLE Event;
    PAFD_BIND_DATA BindInfo;
    ULONG BindInfoLength;

    Status = NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    BindInfoLength = FIELD_OFFSET(AFD_BIND_DATA, Address) + AddressLength;
    BindInfo = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, BindInfoLength);
    if (!BindInfo)
    {
        NtClose(Event);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    BindInfo->ShareType = AFD_SHARE_UNIQUE;
    RtlCopyMemory(&BindInfo->Address, Address, AddressLength);

    Status = NtDeviceIoControlFile(SocketHandle,
                                   Event,
                                   NULL,
                                   NULL,
                                   &IoStatus,
                                   IOCTL_AFD_BIND,
                                   BindInfo,
                                   BindInfoLength,
                                   BindInfo,
                                   BindInfoLength);
    if (Status == STATUS_PENDING)
    {
        NtWaitForSingleObject(Event, FALSE, NULL);
        Status = IoStatus.Status;
    }

    RtlFreeHeap(RtlGetProcessHeap(), 0, BindInfo);
    NtClose(Event);
    return Status;
}

/* A socket named by a path is named by one path. A second entry behind a path shorter than the
 * size of its type is taken into the path when the first entry's length is raised to that size,
 * and a reader that walks the result by its lengths then looks for a header that is not there. */
static
VOID
TestTwoEntryLocalAddress(VOID)
{
    NTSTATUS Status;
    HANDLE Socket;
    UNICODE_STRING LocalTransport = RTL_CONSTANT_STRING(AFUNIX_DEVICE_NAME);
    CHAR Path[MAX_PATH];
    CHAR Directory[MAX_PATH];
    UCHAR Buffer[FIELD_OFFSET(TRANSPORT_ADDRESS, Address) +
                 2 * FIELD_OFFSET(TA_ADDRESS, Address) +
                 TDI_ADDRESS_LENGTH_UNIX + sizeof(TDI_ADDRESS_IP)];
    PTRANSPORT_ADDRESS Address;
    PTA_ADDRESS Second;
    ULONG PathLength, FirstLength, Length;

    if (!GetTempPathA(sizeof(Directory), Directory))
    {
        skip("no temporary directory, error %lu\n", GetLastError());
        return;
    }
    _snprintf(Path, sizeof(Path), "%safd_two_entry_%lu.sock", Directory, GetCurrentProcessId());
    Path[sizeof(Path) - 1] = '\0';
    PathLength = (ULONG)strlen(Path) + 1;
    if (PathLength > TDI_ADDRESS_LENGTH_UNIX)
    {
        skip("the temporary path leaves no room for a socket name\n");
        return;
    }

    Status = AfdCreateSocketOnTransport(&Socket, AF_UNIX, SOCK_STREAM, 0, &LocalTransport);
    ok(NT_SUCCESS(Status), "AfdCreateSocketOnTransport returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;

    /* One path, as long as its characters, and an internet address behind it */
    RtlZeroMemory(Buffer, sizeof(Buffer));
    Address = (PTRANSPORT_ADDRESS)Buffer;
    Address->TAAddressCount = 2;
    Address->Address[0].AddressType = TDI_ADDRESS_TYPE_UNIX;
    Address->Address[0].AddressLength = (USHORT)PathLength;
    RtlCopyMemory(Address->Address[0].Address, Path, PathLength);

    FirstLength = FIELD_OFFSET(TRANSPORT_ADDRESS, Address) +
                  FIELD_OFFSET(TA_ADDRESS, Address) + PathLength;
    Second = (PTA_ADDRESS)(Buffer + FirstLength);
    Second->AddressType = TDI_ADDRESS_TYPE_IP;
    Second->AddressLength = sizeof(TDI_ADDRESS_IP);
    RtlFillMemory(Second->Address, sizeof(TDI_ADDRESS_IP), 0x7f);
    Length = FirstLength + FIELD_OFFSET(TA_ADDRESS, Address) + sizeof(TDI_ADDRESS_IP);

    Status = BindRawAddress(Socket, Buffer, Length);
    ok(Status == STATUS_INVALID_PARAMETER,
       "a bind of two entries on the local transport was answered with 0x%08lx\n", Status);
    trace("two entries on the local transport: 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
        DeleteFileA(Path);

    NtClose(Socket);

    /* The same path as the only entry is still taken, so the check above costs nothing */
    Status = AfdCreateSocketOnTransport(&Socket, AF_UNIX, SOCK_STREAM, 0, &LocalTransport);
    ok(NT_SUCCESS(Status), "AfdCreateSocketOnTransport returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;

    Address->TAAddressCount = 1;
    Status = BindRawAddress(Socket, Buffer, FirstLength);
    ok(NT_SUCCESS(Status), "a bind of the path alone was answered with 0x%08lx\n", Status);

    NtClose(Socket);
    DeleteFileA(Path);
}

/* A datagram socket of the internet takes internet addresses. An address whose type says it is
 * a path says, by its type alone, that it is longer than the request carries, and the socket it
 * was handed to does not speak that type in the first place. */
static
VOID
TestPathAddressOnDatagramSocket(VOID)
{
    NTSTATUS Status;
    HANDLE Socket;
    UCHAR Shortest[SHORTEST_ADDRESS_LENGTH];
    UCHAR Whole[FIELD_OFFSET(TRANSPORT_ADDRESS, Address) + TDI_ADDRESS_LENGTH_UNIX +
                FIELD_OFFSET(TA_ADDRESS, Address)];
    PTRANSPORT_ADDRESS Address;

    Status = AfdCreateSocket(&Socket, AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(NT_SUCCESS(Status), "AfdCreateSocket returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;

    /* The address says one entry of a path, and stops where the path would start */
    RtlZeroMemory(Shortest, sizeof(Shortest));
    Address = (PTRANSPORT_ADDRESS)Shortest;
    Address->TAAddressCount = 1;
    Address->Address[0].AddressType = TDI_ADDRESS_TYPE_UNIX;
    Address->Address[0].AddressLength = 0;

    Status = SendDatagramToRawAddress(Socket, Shortest, sizeof(Shortest));
    ok(!NT_SUCCESS(Status),
       "a send to a path address of no length was answered with 0x%08lx\n", Status);
    trace("the shortest path address was answered with 0x%08lx\n", Status);

    /* The same type, this time as long as the type says, which the socket still does not speak */
    RtlZeroMemory(Whole, sizeof(Whole));
    Address = (PTRANSPORT_ADDRESS)Whole;
    Address->TAAddressCount = 1;
    Address->Address[0].AddressType = TDI_ADDRESS_TYPE_UNIX;
    Address->Address[0].AddressLength = TDI_ADDRESS_LENGTH_UNIX;
    RtlCopyMemory(Address->Address[0].Address, "/tmp/afd-apitest", 17);

    Status = SendDatagramToRawAddress(Socket, Whole, sizeof(Whole));
    ok(!NT_SUCCESS(Status),
       "a send to a whole path address was answered with 0x%08lx\n", Status);
    trace("the whole path address was answered with 0x%08lx\n", Status);

    NtClose(Socket);
}

/* The address the socket does speak still goes out, so the check above costs nothing */
static
VOID
TestInternetAddressStillSends(VOID)
{
    NTSTATUS Status;
    HANDLE Socket;
    struct sockaddr_in Local, Remote;

    Status = AfdCreateSocket(&Socket, AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(NT_SUCCESS(Status), "AfdCreateSocket returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;

    RtlZeroMemory(&Local, sizeof(Local));
    Local.sin_family = AF_INET;
    Local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Local.sin_port = 0;
    Status = AfdBind(Socket, (const struct sockaddr *)&Local, sizeof(Local));
    ok(NT_SUCCESS(Status), "AfdBind returned 0x%08lx\n", Status);

    RtlZeroMemory(&Remote, sizeof(Remote));
    Remote.sin_family = AF_INET;
    Remote.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Remote.sin_port = htons(9);
    Status = AfdSendTo(Socket, "abc", 4, (const struct sockaddr *)&Remote, sizeof(Remote));
    ok(NT_SUCCESS(Status), "AfdSendTo returned 0x%08lx\n", Status);

    NtClose(Socket);
}

START_TEST(address)
{
    TestPathAddressOnDatagramSocket();
    TestTwoEntryLocalAddress();
    TestInternetAddressStillSends();
}
