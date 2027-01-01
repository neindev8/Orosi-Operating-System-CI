/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS TCP/IP protocol driver
 * FILE:        tcpip/interface.c
 * PURPOSE:     Convenient abstraction for getting and setting information
 *              in IP_INTERFACE.
 * PROGRAMMERS: Art Yerkes
 * REVISIONS:
 *   CSH 01/08-2000 Created
 */

#include "precomp.h"

#include <ntifs.h>
#include <ipifcons.h>
#include <icmp.h>
#include <nldef.h>
#include <ifinfo.h>
#include <tcpip_undoc.h>

ULONG NextDefaultAdapter = 0;

#define NTE_DAD_INTERVAL    1000
#define NTE_DAD_ANNOUNCE_INTERVAL 2000
#define NTE_DAD_ANNOUNCE_COUNT    2
#define NTE_DAD_BATCH       16

static PIP_NTE NteFindAddress(
    PIP_INTERFACE Interface,
    IPv4_RAW_ADDRESS Address,
    BOOLEAN UsableOnly)
{
    PLIST_ENTRY Entry;

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if ((!Interface || Nte->Interface == Interface) &&
            Nte->Unicast.Address.IPv4Address == Address &&
            (!UsableOnly || Nte->DadState == IpDadStatePreferred))
            return Nte;
    }

    return NULL;
}

ULONG IfInfoIp4OnLinkPrefixes(TI_IP4_ONLINK_PREFIX *Out, ULONG Max)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    ULONG Count = 0;

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Unicast.Type != IP_ADDRESS_V4 || Nte->Interface == NULL)
            continue;
        if (Count < Max)
        {
            Out[Count].Index = Nte->Interface->Index;
            Out[Count].Address = Nte->Unicast.Address.IPv4Address;
            Out[Count].Mask = Nte->Netmask.Address.IPv4Address;
        }
        Count++;
    }
    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    return Count;
}

static PIP_NTE NteFindPrefix(
    PIP_NTE Nte)
{
    IPv4_RAW_ADDRESS Mask = Nte->Netmask.Address.IPv4Address;
    PLIST_ENTRY Entry;

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Other = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Other != Nte && Other->Interface == Nte->Interface &&
            Other->Netmask.Address.IPv4Address == Mask &&
            !((Other->Unicast.Address.IPv4Address ^ Nte->Unicast.Address.IPv4Address) & Mask))
            return Other;
    }

    return NULL;
}

static BOOLEAN NteIsSubnetBroadcast(
    IPv4_RAW_ADDRESS Address)
{
    PLIST_ENTRY Entry;

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Broadcast.Address.IPv4Address == Address)
            return TRUE;
    }

    return FALSE;
}

static VOID NteRefreshInterface(
    PIP_INTERFACE Interface)
{
    PLIST_ENTRY Entry;

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Interface == Interface && Nte->DadState == IpDadStatePreferred)
        {
            Interface->Netmask = Nte->Netmask;
            Interface->Broadcast = Nte->Broadcast;
            Interface->Unicast = Nte->Unicast;
            return;
        }
    }

    AddrInitIPv4(&Interface->Unicast, 0);
    AddrInitIPv4(&Interface->Netmask, 0);
    AddrInitIPv4(&Interface->Broadcast, 0xFFFFFFFF);
}

NTSTATUS GetInterfaceIPv4Address( PIP_INTERFACE Interface,
				  ULONG TargetType,
				  PULONG Address ) {
    switch( TargetType ) {
    case ADE_UNICAST:
	*Address = Interface->Unicast.Address.IPv4Address;
	break;

    case ADE_ADDRMASK:
	*Address = Interface->Netmask.Address.IPv4Address;
	break;

    case ADE_BROADCAST:
	*Address = Interface->Broadcast.Address.IPv4Address;
	break;

    case ADE_POINTOPOINT:
	*Address = Interface->PointToPoint.Address.IPv4Address;
	break;

    default:
	return STATUS_UNSUCCESSFUL;
    }

    return STATUS_SUCCESS;
}

UINT CountInterfaces() {
    ULONG Count = 0;
    KIRQL OldIrql;
    IF_LIST_ITER(CurrentIF);

    TcpipAcquireSpinLock(&InterfaceListLock, &OldIrql);

    ForEachInterface(CurrentIF) {
	Count++;
    } EndFor(CurrentIF);

    TcpipReleaseSpinLock(&InterfaceListLock, OldIrql);

    return Count;
}

NTSTATUS GetInterfaceSpeed( PIP_INTERFACE Interface, PUINT Speed ) {
    PLAN_ADAPTER IF = (PLAN_ADAPTER)Interface->Context;

    *Speed = IF->Speed;

    return STATUS_SUCCESS;
}

NTSTATUS GetInterfaceName( PIP_INTERFACE Interface,
			   PCHAR NameBuffer,
			   UINT Len ) {
    ULONG ResultSize = 0;
    NTSTATUS Status =
	RtlUnicodeToMultiByteN( NameBuffer,
				Len,
				&ResultSize,
				Interface->Name.Buffer,
				Interface->Name.Length );

    if( NT_SUCCESS(Status) )
	NameBuffer[ResultSize] = 0;
    else
	NameBuffer[0] = 0;

    return Status;
}

PIP_INTERFACE GetMulticastInterface(ULONG Selector)
{
    ULONG HostSelector = DN2H(Selector);
    PIP_INTERFACE Interface = NULL;
    KIRQL OldIrql;
    PIP_NTE Nte;
    IF_LIST_ITER(CurrentIF);

    if (!Selector) return GetDefaultInterface();
    if (HostSelector >= 0x01000000) {
        TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
        Nte = NteFindAddress(NULL, Selector, TRUE);
        if (Nte && IPReferenceInterface(Nte->Interface)) Interface = Nte->Interface;
        TcpipReleaseSpinLock(&NetTableListLock, OldIrql);
        return Interface;
    }
    TcpipAcquireSpinLock(&InterfaceListLock, &OldIrql);
    ForEachInterface(CurrentIF) {
        if (CurrentIF->Index == HostSelector) {
            if (IPReferenceInterface(CurrentIF)) Interface = CurrentIF;
            break;
        }
    } EndFor(CurrentIF);
    TcpipReleaseSpinLock(&InterfaceListLock, OldIrql);
    return Interface;
}

PIP_INTERFACE AddrLocateInterface(
    PIP_ADDRESS MatchAddress)
{
    KIRQL OldIrql;
    PIP_INTERFACE RetIF = NULL;
    PLIST_ENTRY Entry;
    IF_LIST_ITER(CurrentIF);

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink) {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->DadState != IpDadStatePreferred)
            continue;

        if (AddrIsEqual(&Nte->Unicast, MatchAddress) ||
            AddrIsEqual(&Nte->Broadcast, MatchAddress)) {
            if (IPReferenceInterface(Nte->Interface))
                RetIF = Nte->Interface;
            break;
        }
    }

    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    if (Entry != &NetTableListHead)
        return RetIF;

    TcpipAcquireSpinLock(&InterfaceListLock, &OldIrql);

    ForEachInterface(CurrentIF) {
	if( AddrIsEqual( &CurrentIF->Unicast, MatchAddress ) ||
            AddrIsEqual( &CurrentIF->Broadcast, MatchAddress ) ) {
            if (IPReferenceInterface(CurrentIF))
                RetIF = CurrentIF;
            break;
	}
    } EndFor(CurrentIF);

    TcpipReleaseSpinLock(&InterfaceListLock, OldIrql);

    if ((RetIF == NULL) && (MatchAddress->Type == IP_ADDRESS_V4) &&
        ((MatchAddress->Address.IPv4Address & 0xFF) == 127) &&
        (Loopback != NULL) && IPReferenceInterface(Loopback))
    {
        RetIF = Loopback;
    }

    return RetIF;
}

BOOLEAN HasPrefix(
    PIP_ADDRESS Address,
    PIP_ADDRESS Prefix,
    UINT Length)
/*
 * FUNCTION: Determines wether an address has an given prefix
 * ARGUMENTS:
 *     Address = Pointer to address to use
 *     Prefix  = Pointer to prefix to check for
 *     Length  = Length of prefix
 * RETURNS:
 *     TRUE if the address has the prefix, FALSE if not
 * NOTES:
 *     The two addresses must be of the same type
 */
{
    PUCHAR pAddress = (PUCHAR)&Address->Address;
    PUCHAR pPrefix  = (PUCHAR)&Prefix->Address;

    TI_DbgPrint(DEBUG_ROUTER, ("Called. Address (0x%X)  Prefix (0x%X)  Length (%d).\n", Address, Prefix, Length));

#if 0
    TI_DbgPrint(DEBUG_ROUTER, ("Address (%s)  Prefix (%s).\n",
        A2S(Address), A2S(Prefix)));
#endif

    /* Don't report matches for empty prefixes */
    if (Length == 0) {
        return FALSE;
    }

    /* Check that initial integral bytes match */
    while (Length > 8) {
        if (*pAddress++ != *pPrefix++)
            return FALSE;
        Length -= 8;
    }

    /* Check any remaining bits */
    if ((Length > 0) && ((*pAddress >> (8 - Length)) != (*pPrefix >> (8 - Length))))
        return FALSE;

    return TRUE;
}

PIP_INTERFACE GetDefaultInterface(VOID)
{
   KIRQL OldIrql;
   ULONG Index = 0;
   ULONG IfStatus;
   PIP_INTERFACE SelectedIF = NULL;

   IF_LIST_ITER(CurrentIF);

   TcpipAcquireSpinLock(&InterfaceListLock, &OldIrql);
   /* DHCP hack: Always return the adapter without an IP address */
   ForEachInterface(CurrentIF) {
      if (CurrentIF->Context && AddrIsUnspecified(&CurrentIF->Unicast)) {
          GetInterfaceConnectionStatus(CurrentIF, &IfStatus);
          if (IfStatus == MIB_IF_OPER_STATUS_OPERATIONAL && IPReferenceInterface(CurrentIF)) {
              SelectedIF = CurrentIF;
              goto Exit;
          }
      }
   } EndFor(CurrentIF);

   /* Try to continue from the next adapter */
   ForEachInterface(CurrentIF) {
      if (CurrentIF->Context && (Index++ == NextDefaultAdapter)) {
          GetInterfaceConnectionStatus(CurrentIF, &IfStatus);
          if (IfStatus == MIB_IF_OPER_STATUS_OPERATIONAL && IPReferenceInterface(CurrentIF)) {
              NextDefaultAdapter++;
              SelectedIF = CurrentIF;
              goto Exit;
          }
      }
   } EndFor(CurrentIF);

   /* No luck, so we'll choose the first adapter this time */
   Index = 0;
   ForEachInterface(CurrentIF) {
      if (CurrentIF->Context) {
          Index++;
          GetInterfaceConnectionStatus(CurrentIF, &IfStatus);
          if (IfStatus == MIB_IF_OPER_STATUS_OPERATIONAL && IPReferenceInterface(CurrentIF)) {
              NextDefaultAdapter = Index;
              SelectedIF = CurrentIF;
              goto Exit;
          }
      }
   } EndFor(CurrentIF);

   /* Even that didn't work, so we'll just go with loopback */
   NextDefaultAdapter = 0;

   /* There are no physical interfaces on the system
    * so we must pick the loopback interface */
   if (Loopback && IPReferenceInterface(Loopback))
       SelectedIF = Loopback;

Exit:
   TcpipReleaseSpinLock(&InterfaceListLock, OldIrql);
   return SelectedIF;
}

BOOLEAN
HasLoopbackPrefix(
    PIP_ADDRESS Address,
    PIP_ADDRESS Prefix)
{
    if (((Address->Address.IPv4Address & LOOPBACK_ADDRMASK_IPv4) == (LOOPBACK_ADDRESS_IPv4 & LOOPBACK_ADDRMASK_IPv4)) && 
        (Prefix->Address.IPv4Address == LOOPBACK_ADDRESS_IPv4))
        return TRUE;

    return FALSE;
}

PIP_INTERFACE FindOnLinkInterface(PIP_ADDRESS Address)
/*
 * FUNCTION: Checks all on-link prefixes to find out if an address is on-link
 * ARGUMENTS:
 *     Address = Pointer to address to check
 * RETURNS:
 *     Pointer to interface if address is on-link, NULL if not
 */
{
    KIRQL OldIrql;
    PIP_INTERFACE Interface = NULL;
    PLIST_ENTRY Entry;

    TI_DbgPrint(DEBUG_ROUTER, ("Called. Address (0x%X)\n", Address));
    TI_DbgPrint(DEBUG_ROUTER, ("Address (%s)\n", A2S(Address)));

    if (AddrIsUnspecified(Address))
        return GetDefaultInterface();

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink) {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (HasLoopbackPrefix(Address, &Nte->Unicast) ||
            HasPrefix(Address, &Nte->Unicast, AddrCountPrefixBits(&Nte->Netmask)))
        {
            /* A disconnected interface keeps its address, but its subnet is
             * not reachable until the media connects again. */
            if (!IsInterfaceOperational(Nte->Interface) || !IPReferenceInterface(Nte->Interface))
                continue;
            Interface = Nte->Interface;
            break;
        }
    }

    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    return Interface;
}

VOID GetInterfaceConnectionStatus(PIP_INTERFACE Interface, PULONG Result)
{
    PLAN_ADAPTER Adapter = Interface->Context;

    /* Loopback has no adapter context */
    if (Adapter == NULL || Adapter->State == LAN_STATE_STARTED) {
        *Result = MIB_IF_OPER_STATUS_OPERATIONAL;
    }
    else {
        *Result = MIB_IF_OPER_STATUS_DISCONNECTED;
    }
}

BOOLEAN IsInterfaceOperational(PIP_INTERFACE Interface)
{
    ULONG OperStatus;

    GetInterfaceConnectionStatus(Interface, &OperStatus);
    return OperStatus == MIB_IF_OPER_STATUS_OPERATIONAL;
}

UINT CountInterfaceAddresses(PIP_INTERFACE Interface)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    UINT Count = 0;

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        if (CONTAINING_RECORD(Entry, IP_NTE, ListEntry)->Interface == Interface)
            Count++;
    }

    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    return Count;
}

UINT CopyInterfaceAddresses(PIP_INTERFACE Interface, PIPADDR_ENTRY Entries, UINT Count)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    UINT Total = 0;

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Interface != Interface)
            continue;

        if (Total < Count)
        {
            UINT i = Total;

            while (i > 0 && DN2H(Entries[i - 1].Addr) > DN2H(Nte->Unicast.Address.IPv4Address))
            {
                Entries[i] = Entries[i - 1];
                i--;
            }

            RtlZeroMemory(&Entries[i], sizeof(Entries[i]));
            Entries[i].Addr = Nte->Unicast.Address.IPv4Address;
            Entries[i].Index = Interface->Index;
            Entries[i].Mask = Nte->Netmask.Address.IPv4Address;
            Entries[i].BcastAddr = Nte->Broadcast.Address.IPv4Address;
        }
        Total++;
    }

    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    return Total;
}

BOOLEAN IsInterfaceAddress(PIP_INTERFACE Interface, PIP_ADDRESS Address)
{
    KIRQL OldIrql;
    BOOLEAN Found;

    if (Address->Type != IP_ADDRESS_V4)
        return FALSE;

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
    Found = NteFindAddress(Interface, Address->Address.IPv4Address, TRUE) != NULL;
    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    return Found;
}

BOOLEAN IsInterfaceBroadcast(PIP_INTERFACE Interface, PIP_ADDRESS Address)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    BOOLEAN Found = FALSE;

    if (Address->Type != IP_ADDRESS_V4)
        return FALSE;

    if (Address->Address.IPv4Address == 0xFFFFFFFF)
        return TRUE;

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Interface == Interface && AddrIsEqual(&Nte->Broadcast, Address))
        {
            Found = TRUE;
            break;
        }
    }

    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    return Found;
}

BOOLEAN IsInterfaceOnLink(PIP_INTERFACE Interface, PIP_ADDRESS Address)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    BOOLEAN Found = FALSE;

    if (Address->Type != IP_ADDRESS_V4)
        return FALSE;

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Interface == Interface &&
            HasPrefix(Address, &Nte->Unicast, AddrCountPrefixBits(&Nte->Netmask)))
        {
            Found = TRUE;
            break;
        }
    }

    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    return Found;
}

static UINT NteMatchLength(IPv4_RAW_ADDRESS Address1, IPv4_RAW_ADDRESS Address2)
{
    ULONG Difference = DN2H(Address1) ^ DN2H(Address2);
    UINT Length = 0;

    while (Length < 32 && !(Difference & (0x80000000 >> Length)))
        Length++;

    return Length;
}

BOOLEAN GetInterfaceSourceAddress(PIP_INTERFACE Interface, PIP_ADDRESS Destination,
                                  PIP_ADDRESS NextHop, PIP_ADDRESS Source)
{
    BOOLEAN OffLink, OnLink, BestOnLink = FALSE;
    UINT Match, BestMatch = 0;
    PIP_NTE Best = NULL;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    OffLink = NextHop && NextHop->Type == IP_ADDRESS_V4 &&
              !AddrIsUnspecified(NextHop) && !AddrIsEqual(NextHop, Destination);

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);

    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Interface != Interface || Nte->DadState != IpDadStatePreferred)
            continue;

        if (AddrIsEqual(&Nte->Unicast, Destination))
        {
            Best = Nte;
            break;
        }

        OnLink = HasPrefix(Destination, &Nte->Unicast, AddrCountPrefixBits(&Nte->Netmask));
        Match = OffLink ? NteMatchLength(Nte->Unicast.Address.IPv4Address, NextHop->Address.IPv4Address) : 0;

        if (!Best || (OnLink && !BestOnLink) || (OnLink == BestOnLink && Match > BestMatch))
        {
            Best = Nte;
            BestOnLink = OnLink;
            BestMatch = Match;
        }
    }

    if (Best)
        *Source = Best->Unicast;
    else
        *Source = Interface->Unicast;

    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    return Best != NULL;
}

static NTSTATUS NteValidate(PIP_INTERFACE Interface, IPv4_RAW_ADDRESS Address, IPv4_RAW_ADDRESS Netmask)
{
    ULONG HostAddress = DN2H(Address);
    ULONG HostMask = DN2H(Netmask);

    if (~HostMask & (~HostMask + 1))
        return STATUS_INVALID_PARAMETER;

    if (HostAddress == 0 || HostAddress >= 0xE0000000)
        return STATUS_INVALID_PARAMETER;

    if ((HostAddress >> 24) == 127 && Interface != Loopback)
        return STATUS_INVALID_PARAMETER;

    return STATUS_SUCCESS;
}

static VOID NteRelease(PIP_NTE Nte, PIP_NTE Successor)
{
    PIP_INTERFACE Interface = Nte->Interface;
    PNEIGHBOR_CACHE_ENTRY NCE;
    IP_ADDRESS Network;

    TCPRemoveInterfaceAddress(Nte);

    AddrWidenAddress(&Network, &Nte->Unicast, &Nte->Netmask);

    NCE = NBLocateNeighbor(&Nte->Unicast, Interface);
    if (NCE)
    {
        if (Nte->RouteOwner)
            RouterRemoveRoute(&Network, &Nte->Unicast);
        if (AddrIsEqual(&NCE->Address, &Nte->Unicast))
            NBRemoveNeighbor(NCE);
        NBDereferenceNeighbor(NCE);
    }

    if (Successor)
    {
        NCE = NBLocateNeighbor(&Successor->Unicast, Interface);
        if (NCE)
        {
            RouterAddRoute(&Network, &Successor->Netmask, NCE, 1);
            NBDereferenceNeighbor(NCE);
        }
    }

    ExFreePoolWithTag(Nte, NTE_TAG);
}

NTSTATUS IPAddInterfaceAddress(PIP_INTERFACE Interface, IPv4_RAW_ADDRESS Address,
                               IPv4_RAW_ADDRESS Netmask, PULONG Context, PULONG Instance)
{
    PNEIGHBOR_CACHE_ENTRY NCE;
    IP_ADDRESS Network;
    NTSTATUS Status;
    KIRQL OldIrql;
    PIP_NTE Nte;

    PAGED_CODE();

    Status = NteValidate(Interface, Address, Netmask);
    if (!NT_SUCCESS(Status))
        return Status;

    Nte = ExAllocatePoolZero(NonPagedPool, sizeof(IP_NTE), NTE_TAG);
    if (!Nte)
        return STATUS_INSUFFICIENT_RESOURCES;

    Nte->Interface = Interface;
    Nte->Context = Address;
    KeQuerySystemTime(&Nte->Created);
    Nte->PreferredUntil = NTE_LIFETIME_INFINITE;
    Nte->ValidUntil = NTE_LIFETIME_INFINITE;
    Nte->PrefixOrigin = Interface == Loopback ? IpPrefixOriginWellKnown : IpPrefixOriginManual;
    Nte->SuffixOrigin = Interface == Loopback ? IpSuffixOriginWellKnown : IpSuffixOriginManual;
    if (Interface != Loopback && Interface->DadTransmits)
    {
        Nte->DadState = IpDadStateTentative;
        Nte->DadActive = TRUE;
        Nte->DadNext = KeQueryInterruptTime();
    }
    else
    {
        Nte->DadState = IpDadStatePreferred;
    }
    AddrInitIPv4(&Nte->Unicast, Address);
    AddrInitIPv4(&Nte->Netmask, Netmask);
    AddrInitIPv4(&Nte->Broadcast, DN2H(Netmask) >= 0xFFFFFFFE ? 0xFFFFFFFF : (Address | ~Netmask));

    ExAcquireFastMutex(&NetTableMutex);

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
    if (NteFindAddress(NULL, Address, FALSE) || NteIsSubnetBroadcast(Address))
    {
        Status = STATUS_DUPLICATE_OBJECTID;
    }
    else if (Netmask != 0xFFFFFFFF && (Address & ~Netmask) == ~Netmask)
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else
    {
        Nte->RouteOwner = !NteFindPrefix(Nte);
        InsertTailList(&NetTableListHead, &Nte->ListEntry);
        NteRefreshInterface(Interface);
    }
    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    if (!NT_SUCCESS(Status))
    {
        ExReleaseFastMutex(&NetTableMutex);
        ExFreePoolWithTag(Nte, NTE_TAG);
        return Status;
    }

    NCE = NBAddNeighbor(Interface, &Nte->Unicast, Interface->Address,
                        Interface->AddressLength, NUD_PERMANENT, 0);
    if (NCE)
    {
        if (Nte->RouteOwner)
        {
            AddrWidenAddress(&Network, &Nte->Unicast, &Nte->Netmask);
            if (!RouterAddRoute(&Network, &Nte->Netmask, NCE, 1))
                TI_DbgPrint(MIN_TRACE, ("Could not add route due to insufficient resources.\n"));
        }
        NBDereferenceNeighbor(NCE);
    }
    else
    {
        TI_DbgPrint(MIN_TRACE, ("Could not create NCE.\n"));
    }

    TCPAddInterfaceAddress(Nte);

    if (Nte->DadState == IpDadStatePreferred && Interface != Loopback)
        RdiscStart(Interface);

    if (Context)
        *Context = Nte->Context;
    if (Instance)
        *Instance = Nte->Instance;

    ExReleaseFastMutex(&NetTableMutex);

    TiSignalChange();
    TiNsiNotifyIpTable(TI_NSI_FAMILY_IPV4, TI_NSI_TABLE_UNICAST, TI_NSI_CHANGE_ADD);
    TiNsiNotifyIpTable(TI_NSI_FAMILY_IPV4, TI_NSI_TABLE_FORWARD, TI_NSI_CHANGE_ADD);
    return STATUS_SUCCESS;
}

NTSTATUS IPDeleteInterfaceAddress(ULONG Context)
{
    PIP_NTE Nte = NULL, Successor = NULL;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    PAGED_CODE();

    ExAcquireFastMutex(&NetTableMutex);

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Current = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Current->Context == Context)
        {
            Nte = Current;
            break;
        }
    }
    if (Nte)
    {
        RemoveEntryList(&Nte->ListEntry);
        NteRefreshInterface(Nte->Interface);
        if (Nte->RouteOwner && (Successor = NteFindPrefix(Nte)))
            Successor->RouteOwner = TRUE;
    }
    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    if (Nte)
        NteRelease(Nte, Successor);

    ExReleaseFastMutex(&NetTableMutex);

    if (!Nte)
        return STATUS_NOT_FOUND;
    TiSignalChange();
    TiNsiNotifyIpTable(TI_NSI_FAMILY_IPV4, TI_NSI_TABLE_UNICAST, TI_NSI_CHANGE_DELETE);
    TiNsiNotifyIpTable(TI_NSI_FAMILY_IPV4, TI_NSI_TABLE_FORWARD, TI_NSI_CHANGE_DELETE);
    return STATUS_SUCCESS;
}

VOID IPDeleteInterfaceAddresses(PIP_INTERFACE Interface)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    PIP_NTE Nte;

    PAGED_CODE();

    ExAcquireFastMutex(&NetTableMutex);

    for (;;)
    {
        Nte = NULL;

        TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
        for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
        {
            PIP_NTE Current = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

            if (Current->Interface == Interface)
            {
                Nte = Current;
                RemoveEntryList(&Nte->ListEntry);
                break;
            }
        }
        NteRefreshInterface(Interface);
        TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

        if (!Nte)
            break;

        NteRelease(Nte, NULL);
    }

    ExReleaseFastMutex(&NetTableMutex);
    TiSignalChange();
    TiNsiNotifyIpTable(TI_NSI_FAMILY_IPV4, TI_NSI_TABLE_UNICAST, TI_NSI_CHANGE_DELETE);
    TiNsiNotifyIpTable(TI_NSI_FAMILY_IPV4, TI_NSI_TABLE_FORWARD, TI_NSI_CHANGE_DELETE);
}

static
PIP_INTERFACE
IPLocateInterfaceByIndex(ULONG Index)
{
    PIP_INTERFACE Interface = NULL;
    KIRQL OldIrql;
    IF_LIST_ITER(IF);

    TcpipAcquireSpinLock(&InterfaceListLock, &OldIrql);
    ForEachInterface(IF) {
        if (IF->Index == Index) {
            if (IPReferenceInterface(IF))
                Interface = IF;
            break;
        }
    } EndFor(IF);
    TcpipReleaseSpinLock(&InterfaceListLock, OldIrql);
    return Interface;
}

NTSTATUS
IPQueryInterfaceV4(PIP4_INTERFACE_INFO Info)
{
    PIP_INTERFACE Interface = IPLocateInterfaceByIndex(Info->Index);

    if (!Interface)
        return STATUS_NOT_FOUND;
    Info->Metric = IPInterfaceMetric(Interface);
    Info->UseAutomaticMetric = !Interface->ManualMetric;
    Info->PhysicalMedium = Interface->PhysicalMedium;
    Info->Mtu = Interface->MTU;
    Info->RetransmitTime = Interface->RetransmitTime;
    Info->BaseReachableTime = Interface->BaseReachableTime;
    Info->ReachableTime = Interface->ReachableTime;
    Info->DadTransmits = Interface->DadTransmits;
    Info->RouterDiscoveryBehavior = Interface->RouterDiscoveryBehavior;
    Info->PathMtuDiscoveryTimeout = Interface->PathMtuDiscoveryTimeout;
    Info->LinkLocalAddressTimeout = Interface->LinkLocalAddressTimeout;
    Info->SitePrefixLength = Interface->SitePrefixLength;
    RtlCopyMemory(Info->ZoneIndices, Interface->ZoneIndices, sizeof(Info->ZoneIndices));
    Info->Forwarding = Interface->Forwarding;
    Info->WeakHostSend = Interface->WeakHostSend;
    Info->WeakHostReceive = Interface->WeakHostReceive;
    Info->DisableDefaultRoutes = Interface->DisableDefaultRoutes;
    Info->AdvertiseDefaultRoute = Interface->AdvertiseDefaultRoute;
    Info->DhcpRouterDiscovery = Interface->DhcpRouterDiscovery;
    IPDereferenceInterface(Interface);
    return STATUS_SUCCESS;
}

NTSTATUS
IPSetInterfaceV4(PIP4_INTERFACE_INFO Info)
{
    PIP_INTERFACE Interface;
    BOOLEAN Discovery;

    if ((Info->Mtu && Info->Mtu < 576) || !Info->BaseReachableTime || !Info->RetransmitTime ||
        Info->RouterDiscoveryBehavior > 2)
        return STATUS_INVALID_PARAMETER;
    Interface = IPLocateInterfaceByIndex(Info->Index);
    if (!Interface)
        return STATUS_NOT_FOUND;

    Interface->ManualMetric = !Info->UseAutomaticMetric;
    Interface->InterfaceMetric = Info->UseAutomaticMetric ? 0 : Info->Metric;
    if (Info->Mtu)
        Interface->MTU = min(Info->Mtu, Interface->LinkMTU);
    Interface->RetransmitTime = max(Info->RetransmitTime, 500);
    if (Info->BaseReachableTime != Interface->BaseReachableTime)
    {
        Interface->BaseReachableTime = Info->BaseReachableTime;
        Interface->ReachableTime = Info->BaseReachableTime / 2 + (ULONG)(Random() % Info->BaseReachableTime);
    }
    Interface->DadTransmits = Info->DadTransmits;
    Discovery = RdiscEnabled(Interface);
    Interface->RouterDiscoveryBehavior = Info->RouterDiscoveryBehavior;
    Interface->DhcpRouterDiscovery = Info->DhcpRouterDiscovery;
    if (!Discovery && RdiscEnabled(Interface))
        RdiscStart(Interface);
    else if (Discovery && !RdiscEnabled(Interface))
        RdiscStop(Interface);
    Interface->PathMtuDiscoveryTimeout = Info->PathMtuDiscoveryTimeout;
    Interface->LinkLocalAddressTimeout = Info->LinkLocalAddressTimeout;
    Interface->SitePrefixLength = Info->SitePrefixLength;
    RtlCopyMemory(Interface->ZoneIndices, Info->ZoneIndices, sizeof(Interface->ZoneIndices));
    Interface->Forwarding = Info->Forwarding;
    Interface->WeakHostSend = Info->WeakHostSend;
    Interface->WeakHostReceive = Info->WeakHostReceive;
    Interface->DisableDefaultRoutes = Info->DisableDefaultRoutes;
    Interface->AdvertiseDefaultRoute = Info->AdvertiseDefaultRoute;
    IPDereferenceInterface(Interface);
    return STATUS_SUCCESS;
}

BOOLEAN
IPv4AcceptDestination(PIP_INTERFACE Interface, PIP_ADDRESS Destination, PBOOLEAN Forward)
{
    PIP_INTERFACE Owner;
    ULONG Address = DN2H(Destination->Address.IPv4Address);
    BOOLEAN Accept;

    *Forward = FALSE;
    if (Interface == Loopback || Address == 0xFFFFFFFF || (Address & 0xF0000000) == 0xE0000000)
        return TRUE;
    if (AddrIsUnspecified(&Interface->Unicast) || IsInterfaceAddress(Interface, Destination) ||
        IsInterfaceBroadcast(Interface, Destination))
        return TRUE;

    Owner = AddrLocateInterface(Destination);
    if (Owner)
    {
        Accept = Owner == Interface || Interface->WeakHostReceive;
        IPDereferenceInterface(Owner);
        return Accept;
    }
    *Forward = Interface->Forwarding;
    return FALSE;
}

static VOID NteExpiryWorker(PVOID Context);

/* Retires addresses whose lifetimes have run out. Past its preferred lifetime
 * an address is deprecated: it stays usable for what is already bound to it,
 * and reports a preferred lifetime of zero. Past its valid lifetime it is
 * removed through the ordinary delete path, so anything bound to it sees the
 * same thing it would see if the address had been deleted by hand - storing a
 * lifetime and then never acting on it would make the whole field cosmetic.
 *
 * Only addresses that have finished duplicate address detection are
 * deprecated, because the detection pass asserts that an active address is
 * either tentative or preferred. */
static VOID NteLifetimeTimeout(ULONGLONG Now)
{
    ULONG Expired[NTE_DAD_BATCH];
    ULONG Count = 0, i;
    PLIST_ENTRY Entry;
    BOOLEAN Deprecated = FALSE;

    TcpipAcquireSpinLockAtDpcLevel(&NetTableListLock);
    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->ValidUntil != NTE_LIFETIME_INFINITE && Now >= Nte->ValidUntil)
        {
            if (!Nte->RemovalQueued && Count < NTE_DAD_BATCH)
            {
                Nte->RemovalQueued = TRUE;
                Expired[Count++] = Nte->Context;
            }
            continue;
        }

        if (Nte->PreferredUntil != NTE_LIFETIME_INFINITE && Now >= Nte->PreferredUntil &&
            Nte->DadState == IpDadStatePreferred && !Nte->DadActive)
        {
            Nte->DadState = IpDadStateDeprecated;
            Deprecated = TRUE;
        }
    }
    TcpipReleaseSpinLockFromDpcLevel(&NetTableListLock);

    /* Same reason as the write path: a reader is served from a cached table
     * and would go on being told the address is preferred. */
    if (Deprecated)
    {
        TiSignalChange();
        TiNsiNotifyIpTable(TI_NSI_FAMILY_IPV4, TI_NSI_TABLE_UNICAST, TI_NSI_CHANGE_PARAMETER);
    }

    for (i = 0; i < Count; i++)
    {
        if (ChewCreate(NteExpiryWorker, (PVOID)(ULONG_PTR)Expired[i]))
            continue;

        /* The queue refused the item, so let the next tick try again rather
         * than leave an address that is past its lifetime up for ever. The
         * worst a racing writer can cause is one extra attempt, which the
         * delete path already answers with "not found". */
        TcpipAcquireSpinLockAtDpcLevel(&NetTableListLock);
        for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
        {
            PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

            if (Nte->Context == Expired[i])
            {
                Nte->RemovalQueued = FALSE;
                break;
            }
        }
        TcpipReleaseSpinLockFromDpcLevel(&NetTableListLock);
    }
}

VOID NteDadTimeout(VOID)
{
    struct
    {
        PIP_INTERFACE Interface;
        IPv4_RAW_ADDRESS Address;
        BOOLEAN Announce;
        BOOLEAN Promoted;
    } Pending[NTE_DAD_BATCH];
    ULONGLONG Now = KeQueryInterruptTime();
    PLIST_ENTRY Entry;
    ULONG Count = 0, i;

    TcpipAcquireSpinLockAtDpcLevel(&NetTableListLock);
    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead && Count < NTE_DAD_BATCH; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (!Nte->DadActive || Now < Nte->DadNext || !IPReferenceInterface(Nte->Interface))
            continue;

        ASSERT(Nte->DadState == IpDadStateTentative || Nte->DadState == IpDadStatePreferred);
        ASSERT(Nte->DadAnnounces < NTE_DAD_ANNOUNCE_COUNT);
        Pending[Count].Interface = Nte->Interface;
        Pending[Count].Address = Nte->Unicast.Address.IPv4Address;
        Pending[Count].Announce = Nte->DadAnnounces != 0 || Nte->DadProbes >= Nte->Interface->DadTransmits;
        Pending[Count].Promoted = FALSE;
        if (Pending[Count].Announce)
        {
            if (Nte->DadState == IpDadStateTentative)
            {
                Nte->DadState = IpDadStatePreferred;
                NteRefreshInterface(Nte->Interface);
                Pending[Count].Promoted = TRUE;
            }
            if (++Nte->DadAnnounces == NTE_DAD_ANNOUNCE_COUNT)
                Nte->DadActive = FALSE;
            else
                Nte->DadNext = Now + (ULONGLONG)NTE_DAD_ANNOUNCE_INTERVAL * 10000;
        }
        else
        {
            ASSERT(Nte->DadAnnounces == 0);
            Nte->DadProbes++;
            Nte->DadNext = max(Nte->DadNext + (ULONGLONG)NTE_DAD_INTERVAL * 10000, Now);
        }
        Count++;
    }
    TcpipReleaseSpinLockFromDpcLevel(&NetTableListLock);

    NteLifetimeTimeout(Now);

    for (i = 0; i < Count; i++)
    {
        ARPTransmitDad(Pending[i].Interface, Pending[i].Address, Pending[i].Announce);
        if (Pending[i].Promoted)
        {
            NBSolicitIncomplete(Pending[i].Interface);
            RdiscStart(Pending[i].Interface);
            TiSignalChange();
            TiNsiNotifyIpTable(TI_NSI_FAMILY_IPV4, TI_NSI_TABLE_UNICAST, TI_NSI_CHANGE_PARAMETER);
        }
        IPDereferenceInterface(Pending[i].Interface);
    }
}

VOID NteDadConflict(PIP_INTERFACE Interface, IPv4_RAW_ADDRESS Sender, IPv4_RAW_ADDRESS Target, PVOID SenderLinkAddress)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    BOOLEAN Changed = FALSE;

    if (Interface->AddressLength && RtlEqualMemory(SenderLinkAddress, Interface->Address, Interface->AddressLength))
        return;

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);
        IPv4_RAW_ADDRESS Address = Nte->Unicast.Address.IPv4Address;

        if (Nte->Interface != Interface || !Nte->DadActive || Nte->DadAnnounces != 0)
            continue;
        if (Sender == Address || (Sender == 0 && Target == Address))
        {
            BOOLEAN WasPreferred = (BOOLEAN)(Nte->DadState == IpDadStatePreferred);

            Nte->DadState = IpDadStateDuplicate;
            Nte->DadActive = FALSE;
            if (WasPreferred)
                NteRefreshInterface(Interface);
            Changed = TRUE;
            TI_DbgPrint(MIN_TRACE, ("Duplicate address %lx on interface %lu\n", DN2H(Address), Interface->Index));
        }
    }
    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);
    if (Changed)
    {
        TiSignalChange();
        TiNsiNotifyIpTable(TI_NSI_FAMILY_IPV4, TI_NSI_TABLE_UNICAST, TI_NSI_CHANGE_PARAMETER);
    }
}

/* Removing an address takes a mutex, and the lifetime check runs in a DPC, so
 * the removal is handed to a worker. The address itself is the context: it is
 * what IPDeleteInterfaceAddress takes and it fits in the pointer, so there is
 * nothing to allocate and nothing to leak if the queue refuses the item. */
static VOID NteExpiryWorker(PVOID Context)
{
    IPDeleteInterfaceAddress((ULONG)(ULONG_PTR)Context);
}

/* How much of a lifetime is left, in seconds, for a caller to read. An
 * instant already past reads as zero rather than as a huge number, which is
 * what a deprecated address should look like. */
static ULONG NteSecondsLeft(ULONGLONG Until)
{
    ULONGLONG Now;

    if (Until == NTE_LIFETIME_INFINITE)
        return NTE_SECONDS_INFINITE;

    Now = KeQueryInterruptTime();
    if (Until <= Now)
        return 0;

    return (ULONG)min((Until - Now) / 10000000ULL, NTE_SECONDS_INFINITE - 1);
}

/* The reverse, for a lifetime a caller has asked for. */
static ULONGLONG NteUntilFromSeconds(ULONG Seconds)
{
    if (Seconds == NTE_SECONDS_INFINITE)
        return NTE_LIFETIME_INFINITE;

    return KeQueryInterruptTime() + (ULONGLONG)Seconds * 10000000ULL;
}

/* Writes the fields of an existing address that a caller is allowed to
 * change. The address has to be there already: this never creates one, and
 * says so plainly rather than quietly doing nothing, because a caller told
 * nothing went wrong will believe the address it named now holds what it
 * asked for.
 *
 * The DAD state is deliberately not writable. Windows 11 26100 ignores a
 * caller-set DadState, measured rather than assumed, so accepting one here
 * would be a difference from Windows and not a feature. */
/* Write an address's read-write fields, and its on-link prefix with them.
 *
 * The prefix comes in here rather than through the row because what this
 * writes has no field for one, and because the two have to be decided
 * together: every refusal below happens before anything is applied, so a
 * caller that is told no can be sure nothing moved. Applying the lifetimes
 * first and then refusing the prefix would be the partial success this
 * table's tests exist to catch.
 *
 * Measured on Windows 11 26100, in
 * win11-26100-setunicastipaddressentry-prefix-change.txt run j107: a
 * changed prefix returns success and the address reads back with it, and
 * the new network appears in the route table. Taking 10.0.2.77 from /24 to
 * /16 adds 10.0.0.0/16 and 10.0.255.255/32, and leaves 10.0.2.0/24 where it
 * is, because the DHCP address still holds that network. The /24 goes only
 * when the address holding it is the one that moves. A prefix longer than
 * the family allows is refused with ERROR_INVALID_PARAMETER and the address
 * keeps what it had; 0 and 32 are both accepted and stored as given.
 *
 * Three things hold a prefix and they move together or not at all: the
 * address's mask and the broadcast that comes off it, the on-link route,
 * which is a route to a network and so changes when the network does, and
 * the copy lwIP keeps on its netif, which is what the transport reads to
 * decide what is on-link.
 */
NTSTATUS IPSetAddressRwV4(PIP4_ADDRESS_INFO Info, ULONG Prefix, BOOLEAN PrefixChanged)
{
    NTSTATUS Status = STATUS_NOT_FOUND;
    IPv4_RAW_ADDRESS Netmask = 0;
    IP_ADDRESS OldNetwork, NewNetwork;
    PNEIGHBOR_CACHE_ENTRY NCE;
    PIP_NTE Found = NULL, Successor = NULL;
    BOOLEAN LeftOldNetwork = FALSE, OwnsNewNetwork = FALSE;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    if (Info->ValidLifetime < Info->PreferredLifetime)
        return STATUS_INVALID_PARAMETER;

    if (PrefixChanged)
    {
        if (Prefix > 32)
            return STATUS_INVALID_PARAMETER;

        /* A prefix of zero covers everything, and shifting a 32-bit word by
         * 32 is not defined, so that one case is written out. */
        Netmask = DH2N(Prefix != 0 ? (0xFFFFFFFFu << (32 - Prefix)) : 0);
    }

    ExAcquireFastMutex(&NetTableMutex);

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Interface->Index != Info->Index ||
            Nte->Unicast.Address.IPv4Address != Info->Address)
        {
            continue;
        }

        /* An address already queued for removal is on its way out, and the
         * worker will delete it whatever is written here. Extending the
         * lifetime of such an address reads back as a success that the next
         * worker pass undoes, so it is refused instead. */
        if (Nte->RemovalQueued)
        {
            Status = STATUS_NOT_FOUND;
            break;
        }

        /* The all-ones host address of a prefix is that prefix's directed
         * broadcast, and an address cannot be added on one. A prefix change
         * that would turn this address into one is refused for the same
         * reason, which is the check the add path makes. Refused here, with
         * nothing written yet. */
        if (PrefixChanged && Netmask != 0xFFFFFFFF &&
            (Info->Address & ~Netmask) == ~Netmask)
        {
            Status = STATUS_INVALID_PARAMETER;
            break;
        }

        /* Nothing below this refuses. */
        Nte->PreferredUntil = NteUntilFromSeconds(Info->PreferredLifetime);
        Nte->ValidUntil = NteUntilFromSeconds(Info->ValidLifetime);
        Nte->PrefixOrigin = Info->Origin;
        Nte->SuffixOrigin = Info->SuffixOrigin;

        /* Deprecation is what the preferred lifetime running out does, so a
         * preferred lifetime that now ends in the future undoes it. Without
         * this, the caller reads back a positive preferred lifetime on an
         * address that is still deprecated, which is two answers to the same
         * question. */
        if (Nte->DadState == IpDadStateDeprecated &&
            NteSecondsLeft(Nte->PreferredUntil) != 0)
        {
            Nte->DadState = IpDadStatePreferred;
        }

        if (PrefixChanged && Nte->Netmask.Address.IPv4Address != Netmask)
        {
            AddrWidenAddress(&OldNetwork, &Nte->Unicast, &Nte->Netmask);

            /* Who answers for the network being left. The removal path hands
             * the route to a survivor on the same network rather than taking
             * it away, and an address moving off that network is the same
             * event as far as the others on it are concerned. Found before
             * the mask changes, because that is what decides the network. */
            if (Nte->RouteOwner)
            {
                Successor = NteFindPrefix(Nte);
                LeftOldNetwork = TRUE;
            }

            AddrInitIPv4(&Nte->Netmask, Netmask);
            AddrInitIPv4(&Nte->Broadcast,
                         DN2H(Netmask) >= 0xFFFFFFFE
                             ? 0xFFFFFFFF
                             : (Info->Address | ~Netmask));

            /* And who answers for the network being joined: an address that
             * arrives on a network another one already holds does not take
             * the route from it. */
            Nte->RouteOwner = !NteFindPrefix(Nte);
            OwnsNewNetwork = Nte->RouteOwner;
            if (Successor)
                Successor->RouteOwner = TRUE;

            AddrWidenAddress(&NewNetwork, &Nte->Unicast, &Nte->Netmask);

            /* The interface reports the mask of its preferred address, so it
             * has to be asked again now that one of them has moved. */
            NteRefreshInterface(Nte->Interface);
            Found = Nte;
        }

        Status = STATUS_SUCCESS;
        break;
    }
    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    if (Found)
    {
        if (LeftOldNetwork)
        {
            NCE = NBLocateNeighbor(&Found->Unicast, Found->Interface);
            if (NCE)
            {
                RouterRemoveRoute(&OldNetwork, &Found->Unicast);
                NBDereferenceNeighbor(NCE);
            }

            if (Successor)
            {
                NCE = NBLocateNeighbor(&Successor->Unicast, Found->Interface);
                if (NCE)
                {
                    RouterAddRoute(&OldNetwork, &Successor->Netmask, NCE, 1);
                    NBDereferenceNeighbor(NCE);
                }
            }
        }

        if (OwnsNewNetwork)
        {
            NCE = NBLocateNeighbor(&Found->Unicast, Found->Interface);
            if (NCE)
            {
                if (!RouterAddRoute(&NewNetwork, &Found->Netmask, NCE, 1))
                    TI_DbgPrint(MIN_TRACE, ("Could not add route due to insufficient resources.\n"));
                NBDereferenceNeighbor(NCE);
            }
        }

        /* lwIP holds the mask it was given when the address went on, and the
         * transport routes from that copy rather than from this table. */
        TCPSetInterfaceAddressPrefix(Found);
    }

    ExReleaseFastMutex(&NetTableMutex);

    return Status;
}

NTSTATUS IPSetAddressV4(PIP4_ADDRESS_INFO Info)
{
    NTSTATUS Status = STATUS_NOT_FOUND;
    PIP_INTERFACE Promoted = NULL;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    if (Info->Origin != IpPrefixOriginDhcp)
        return STATUS_INVALID_PARAMETER;

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Interface->Index != Info->Index || Nte->Unicast.Address.IPv4Address != Info->Address)
            continue;

        if (Nte->DadState == IpDadStateTentative && IPReferenceInterface(Nte->Interface))
        {
            ASSERT(Nte->DadActive && Nte->DadAnnounces == 0);
            Nte->DadState = IpDadStatePreferred;
            NteRefreshInterface(Nte->Interface);
            Promoted = Nte->Interface;
        }
        Info->DadState = Nte->DadState;
        Status = STATUS_SUCCESS;
        break;
    }
    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    if (Promoted)
    {
        RdiscStart(Promoted);
        TiSignalChange();
        IPDereferenceInterface(Promoted);
    }

    return Status;
}

NTSTATUS IPQueryAddressV4(PIP4_ADDRESS_INFO Info)
{
    NTSTATUS Status = STATUS_NOT_FOUND;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    TcpipAcquireSpinLock(&NetTableListLock, &OldIrql);
    for (Entry = NetTableListHead.Flink; Entry != &NetTableListHead; Entry = Entry->Flink)
    {
        PIP_NTE Nte = CONTAINING_RECORD(Entry, IP_NTE, ListEntry);

        if (Nte->Interface->Index == Info->Index && Nte->Unicast.Address.IPv4Address == Info->Address)
        {
            Info->DadState = Nte->DadState;
            Info->CreationTime = Nte->Created;
            Info->PreferredLifetime = NteSecondsLeft(Nte->PreferredUntil);
            Info->ValidLifetime = NteSecondsLeft(Nte->ValidUntil);
            Info->Origin = Nte->PrefixOrigin;
            Info->SuffixOrigin = Nte->SuffixOrigin;
            Status = STATUS_SUCCESS;
            break;
        }
    }
    TcpipReleaseSpinLock(&NetTableListLock, OldIrql);

    return Status;
}
