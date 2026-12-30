/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             drivers/net/tdihelpers/tdiconn.c
 * PURPOSE:          Ancillary functions driver
 * PROGRAMMER:       Art Yerkes (ayerkes@speakeasy.net)
 * UPDATE HISTORY:
 * 20040708 Created
 * 20251021 Moved to tdihelpers since it is used by 2 drivers (AFD, NETIO) now
 */

#include <afd.h>
#include <reactos/tdiunix.h>
#include <reactos/tdibth.h>

#ifdef UNIMPLEMENTED
#undef UNIMPLEMENTED
#endif

/* If you want to see the DPRINT() output in your debugger,
 * remove the following line (or comment it out) */
#define NDEBUG
#include <reactos/debug.h>

UINT TdiAddressSizeFromType( UINT AddressType ) {
    switch( AddressType ) {
    case TDI_ADDRESS_TYPE_UNIX:
        return TDI_ADDRESS_LENGTH_UNIX;
    case TDI_ADDRESS_TYPE_BTH:
        return TDI_ADDRESS_LENGTH_BTH;
    case TDI_ADDRESS_TYPE_IP:
        return TDI_ADDRESS_LENGTH_IP;
    case TDI_ADDRESS_TYPE_IP6:
        return TDI_ADDRESS_LENGTH_IP6;
    case TDI_ADDRESS_TYPE_APPLETALK:
        return TDI_ADDRESS_LENGTH_APPLETALK;
    case TDI_ADDRESS_TYPE_NETBIOS:
        return TDI_ADDRESS_LENGTH_NETBIOS;
    /* case TDI_ADDRESS_TYPE_NS: */
    case TDI_ADDRESS_TYPE_IPX:
        return TDI_ADDRESS_LENGTH_IPX;
    case TDI_ADDRESS_TYPE_VNS:
        return TDI_ADDRESS_LENGTH_VNS;
    default:
        DbgPrint("TdiAddressSizeFromType - invalid type: %x\n", AddressType);
        return 0;
    }
}

BOOLEAN TdiAddressIsVariableLength( UINT AddressType ) {
    /* A path is as long as the characters in it, and a caller gives only those: a socket of the
     * local transport is named by a path of up to the length its type allows, and an unnamed one
     * by no path at all. Every other type here has exactly one length. */
    return AddressType == TDI_ADDRESS_TYPE_UNIX;
}

/* The room an entry takes once it is stored. A reader of a stored address copies the size of its
 * type, so an address that arrived shorter than that is kept padded to it; the bytes the caller
 * did not give are zero, which is what a shorter path means. */
static UINT TaStoredLengthOfAddress( PTA_ADDRESS Addr ) {
    UINT TypeSize;

    /* Only a type whose address is as long as what it names can arrive short; for every other
     * type the length that arrived is the length of the type, and padding would say nothing. */
    if( !TdiAddressIsVariableLength( Addr->AddressType ) )
        return Addr->AddressLength;

    TypeSize = TdiAddressSizeFromType( Addr->AddressType );
    if( TypeSize && Addr->AddressLength < TypeSize )
        return TypeSize;

    return Addr->AddressLength;
}

UINT TaLengthOfAddress( PTA_ADDRESS Addr )
{
    UINT AddrLen = Addr->AddressLength;

    AddrLen += 2 * sizeof( USHORT );

    DPRINT("AddrLen %x\n", AddrLen);

    return AddrLen;
}

UINT TaLengthOfTransportAddress( PTRANSPORT_ADDRESS Addr )
{
    UINT AddrLen = TaLengthOfAddress(&Addr->Address[0]);
    UINT NextLen;

    if (Addr->TAAddressCount == 2)
    {
        NextLen = TaLengthOfAddress((PTA_ADDRESS)((PUCHAR)&Addr->Address[0] + AddrLen));
        AddrLen += NextLen;
    }

    AddrLen += sizeof(ULONG);

    DPRINT("AddrLen %x\n", AddrLen);

    return AddrLen;
}

UINT TaLengthOfTransportAddressByType(UINT AddressType)
{
    UINT AddrLen = TdiAddressSizeFromType(AddressType);

    if (!AddrLen)
        return 0;

    AddrLen += sizeof(ULONG) + 2 * sizeof(USHORT);

    DPRINT("AddrLen %x\n", AddrLen);

    return AddrLen;
}

VOID TaCopyTransportAddressInPlace( PTRANSPORT_ADDRESS Target,
                                    PTRANSPORT_ADDRESS Source ) {
    UINT AddrLen = TaLengthOfTransportAddress( Source );
    RtlCopyMemory( Target, Source, AddrLen );
}

static PTRANSPORT_ADDRESS TaCopyAddress( PTRANSPORT_ADDRESS OtherAddress, BOOLEAN PadToType ) {
    UINT Count, i, SrcOffset, DstOffset, AddrLen;
    PTRANSPORT_ADDRESS A;
    PTA_ADDRESS Src, Dst;

    if( OtherAddress->TAAddressCount < 1 )
        return NULL;

    Count = OtherAddress->TAAddressCount == 2 ? 2 : 1;

    /* What the copy will take: each entry padded to the size of its type */
    AddrLen = sizeof(ULONG);
    SrcOffset = 0;
    for( i = 0; i < Count; i++ ) {
        Src = (PTA_ADDRESS)((PUCHAR)&OtherAddress->Address[0] + SrcOffset);
        AddrLen += 2 * sizeof(USHORT) +
                   ( PadToType ? TaStoredLengthOfAddress( Src ) : Src->AddressLength );
        SrcOffset += TaLengthOfAddress( Src );
    }

    A = ExAllocatePoolWithTag(NonPagedPool,
                              AddrLen,
                              TAG_AFD_TRANSPORT_ADDRESS);

    if( !A )
        return NULL;

    RtlZeroMemory( A, AddrLen );
    A->TAAddressCount = Count;

    SrcOffset = 0;
    DstOffset = 0;
    for( i = 0; i < Count; i++ ) {
        Src = (PTA_ADDRESS)((PUCHAR)&OtherAddress->Address[0] + SrcOffset);
        Dst = (PTA_ADDRESS)((PUCHAR)&A->Address[0] + DstOffset);

        Dst->AddressType = Src->AddressType;
        Dst->AddressLength = PadToType ? (USHORT)TaStoredLengthOfAddress( Src )
                                       : Src->AddressLength;
        /* Only the bytes the caller gave; the padding stays zero */
        RtlCopyMemory( Dst->Address, Src->Address, Src->AddressLength );

        SrcOffset += TaLengthOfAddress( Src );
        DstOffset += 2 * sizeof(USHORT) + Dst->AddressLength;
    }

    return A;
}

/* A copy of the address as it arrived. What a socket is told its peer's name is comes from this,
 * and on Windows that name is as long as the address that was given for the peer. */
PTRANSPORT_ADDRESS TaCopyTransportAddress( PTRANSPORT_ADDRESS OtherAddress ) {
    return TaCopyAddress( OtherAddress, FALSE );
}

/* A copy with each entry as long as its type, for an address this driver hands on to a reader
 * that makes its room by the type. A path shorter than the type keeps its own characters and the
 * rest of the room is zero. */
PTRANSPORT_ADDRESS TaCopyTransportAddressPadded( PTRANSPORT_ADDRESS OtherAddress ) {
    return TaCopyAddress( OtherAddress, TRUE );
}

NTSTATUS TdiBuildNullTransportAddressInPlace(PTRANSPORT_ADDRESS A, UINT AddressType)
{
    A->TAAddressCount = 1;

    A->Address[0].AddressLength = TdiAddressSizeFromType(AddressType);
    if (!A->Address[0].AddressLength)
        return STATUS_INVALID_PARAMETER;

    A->Address[0].AddressType = AddressType;

    RtlZeroMemory(A->Address[0].Address, A->Address[0].AddressLength);

    return STATUS_SUCCESS;
}

PTRANSPORT_ADDRESS TaBuildNullTransportAddress(UINT AddressType)
{
    UINT AddrLen;
    PTRANSPORT_ADDRESS A;

    AddrLen = TaLengthOfTransportAddressByType(AddressType);
    if (!AddrLen)
        return NULL;

    A = ExAllocatePoolWithTag(NonPagedPool, AddrLen, TAG_AFD_TRANSPORT_ADDRESS);

    if (A)
    {
        if (TdiBuildNullTransportAddressInPlace(A, AddressType) != STATUS_SUCCESS)
        {
            ExFreePoolWithTag(A, TAG_AFD_TRANSPORT_ADDRESS);
            return NULL;
        }
    }

    return A;
}

NTSTATUS TdiBuildNullConnectionInfoInPlace
( PTDI_CONNECTION_INFORMATION ConnInfo,
  ULONG Type )
/*!
 * @brief Builds a NULL TDI connection information structure
 *
 * @param    ConnectionInfo = Address of buffer to place connection information
 * @param    Type           = TDI style address type (TDI_ADDRESS_TYPE_XXX).
 *
 * @return   Status of operation
 */
{
    ULONG TdiAddressSize;
    PTRANSPORT_ADDRESS TransportAddress;

    TdiAddressSize = TaLengthOfTransportAddressByType(Type);
    if (!TdiAddressSize)
    {
        DPRINT("Invalid parameter\n");
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(ConnInfo,
                  sizeof(TDI_CONNECTION_INFORMATION) +
                  TdiAddressSize);

    ConnInfo->OptionsLength = sizeof(ULONG);
    ConnInfo->RemoteAddressLength = TdiAddressSize;
    ConnInfo->RemoteAddress = TransportAddress =
        (PTRANSPORT_ADDRESS)&ConnInfo[1];

    return TdiBuildNullTransportAddressInPlace(TransportAddress, Type);
}

NTSTATUS TdiBuildNullConnectionInfo
( PTDI_CONNECTION_INFORMATION *ConnectionInfo,
  ULONG Type )
/*!
 * @brief Builds a NULL TDI connection information structure
 *
 * @param    ConnectionInfo = Address of buffer pointer to allocate connection
 *                            information in
 * @param    Type           = TDI style address type (TDI_ADDRESS_TYPE_XXX).
 *
 * @return   Status of operation
 */
{
    PTDI_CONNECTION_INFORMATION ConnInfo;
    ULONG TdiAddressSize;
    NTSTATUS Status;

    TdiAddressSize = TaLengthOfTransportAddressByType(Type);
    if (!TdiAddressSize) {
        DPRINT("Invalid parameter\n");
        *ConnectionInfo = NULL;
        return STATUS_INVALID_PARAMETER;
    }

    ConnInfo = (PTDI_CONNECTION_INFORMATION)
        ExAllocatePoolWithTag(NonPagedPool,
                              sizeof(TDI_CONNECTION_INFORMATION) + TdiAddressSize,
                              TAG_AFD_TDI_CONNECTION_INFORMATION);
    if (!ConnInfo) {
        *ConnectionInfo = NULL;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = TdiBuildNullConnectionInfoInPlace( ConnInfo, Type );

    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(ConnInfo, TAG_AFD_TDI_CONNECTION_INFORMATION);
        ConnInfo = NULL;
    }

    *ConnectionInfo = ConnInfo;

    return Status;
}


NTSTATUS
TdiBuildConnectionInfoInPlace
( PTDI_CONNECTION_INFORMATION ConnectionInfo,
  PTRANSPORT_ADDRESS Address ) {
    NTSTATUS Status = STATUS_SUCCESS;

    _SEH2_TRY {
        /* The room was made for an address of this type, which may be more than the address
         * itself carries: a path is as long as its characters. Take what the address says it
         * holds and no more, leave the rest of the room as the zeros it was given, and say the
         * length of the type, which is what the readers of this information copy. */
        UINT Carried = TaLengthOfTransportAddress( Address );
        UINT Room = ConnectionInfo->RemoteAddressLength;
        PTRANSPORT_ADDRESS Target = (PTRANSPORT_ADDRESS)ConnectionInfo->RemoteAddress;
        UINT TypeSize;

        RtlCopyMemory( ConnectionInfo->RemoteAddress,
                       Address,
                       Carried < Room ? Carried : Room );

        if( Room >= FIELD_OFFSET(TRANSPORT_ADDRESS, Address) + FIELD_OFFSET(TA_ADDRESS, Address) )
        {
            TypeSize = TdiAddressSizeFromType( Target->Address[0].AddressType );
            if( TypeSize && Target->Address[0].AddressLength < TypeSize )
            {
                Target->Address[0].AddressLength = (USHORT)TypeSize;
                /* What followed the first entry is inside it now, so there is one entry: a
                 * reader that walks this by the lengths must not look for a second header. */
                Target->TAAddressCount = 1;
            }
        }
    } _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER) {
        Status = _SEH2_GetExceptionCode();
    } _SEH2_END;

    return Status;
}


NTSTATUS
TdiBuildConnectionInfo
( PTDI_CONNECTION_INFORMATION *ConnectionInfo,
  PTRANSPORT_ADDRESS Address ) {
    NTSTATUS Status = TdiBuildNullConnectionInfo
        ( ConnectionInfo, Address->Address[0].AddressType );

    if( NT_SUCCESS(Status) )
        TdiBuildConnectionInfoInPlace( *ConnectionInfo, Address );

    return Status;
}
