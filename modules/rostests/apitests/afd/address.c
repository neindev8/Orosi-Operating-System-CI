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
    TestInternetAddressStillSends();
}
