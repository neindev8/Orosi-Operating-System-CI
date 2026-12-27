/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel-mode IP Helper tables and change notifications over the network store
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * The interface, address and route tables are read from the NSI providers
 * tcpip.sys registers (sdk/include/wine/nsi.h row layouts) and converted to the
 * public MIB rows of netioapi.h. A change notification is a pair of change
 * requests (one per address family) queued in the store: when one completes, a
 * worker re-queues it, enumerates the table again, compares it with the copy it
 * holds and calls the client once per row that was added, deleted or changed,
 * at PASSIVE_LEVEL. CancelMibChangeNotify2 returns only when no callback is
 * running and none can start any more.
 */

#include <ntifs.h>
#include <netiodef.h>
#include <ws2def.h>
#include <ws2ipdef.h>
#define IPHLPAPI_DLL_LINKAGE
#include <netioapi.h>
#include <ipifcons.h>
#include <nsikm.h>

/* wine/nsi.h is a user-mode header: give it the Win32 names it uses, keep winioctl.h out */
typedef UCHAR BYTE;
typedef ULONG DWORD;
typedef unsigned int UINT;
typedef struct _OVERLAPPED OVERLAPPED;
#include <tcpmib.h>
#define WINAPI NTAPI
#define _WINIOCTL_
#include <wine/nsi.h>

#define NETIO_IPHLP_TAG 'hIeN'
#define NETIO_MIB_TAG   'nMeN'

typedef enum _NETIO_MIB_KIND
{
    NetioMibInterface,
    NetioMibUnicast,
    NetioMibRoute
} NETIO_MIB_KIND;

/* Raw rows of one NSI table, in one allocation */
typedef struct _NETIO_NSI_ROWS
{
    ULONG Count;
    PUCHAR Keys;
    PUCHAR Rw;
    PUCHAR Dynamic;
    PUCHAR Static;
    PVOID Memory;
} NETIO_NSI_ROWS, *PNETIO_NSI_ROWS;

typedef struct _NETIO_MIB_NOTIFIER NETIO_MIB_NOTIFIER, *PNETIO_MIB_NOTIFIER;

typedef struct _NETIO_MIB_LEG
{
    PNETIO_MIB_NOTIFIER Owner;
    ADDRESS_FAMILY Family;
    BOOLEAN Used;
    BOOLEAN Pending;
    PIRP Irp;
    PVOID Rows;      /* converted MIB rows, paged */
    ULONG Count;
} NETIO_MIB_LEG, *PNETIO_MIB_LEG;

struct _NETIO_MIB_NOTIFIER
{
    LIST_ENTRY Link;
    NETIO_MIB_KIND Kind;
    PVOID Callback;
    PVOID CallerContext;
    KSPIN_LOCK Lock;
    BOOLEAN Cancelling;
    BOOLEAN WorkQueued;
    BOOLEAN InitialPending;
    ULONG Dirty;
    KEVENT Idle;
    WORK_QUEUE_ITEM Work;
    NETIO_MIB_LEG Leg[2];
};

static LIST_ENTRY NetioMibNotifiers = { &NetioMibNotifiers, &NetioMibNotifiers };
static KSPIN_LOCK NetioMibListLock;

static const NSI_ROW_SIZES NetioIfInfoSizes =
    { sizeof(NET_LUID), sizeof(struct nsi_ndis_ifinfo_rw), sizeof(struct nsi_ndis_ifinfo_dynamic), sizeof(struct nsi_ndis_ifinfo_static) };
static const NSI_ROW_SIZES NetioIpInterfaceSizes =
    { sizeof(struct nsi_ip_interface_key), sizeof(struct nsi_ip_interface_rw), sizeof(struct nsi_ip_interface_dynamic), sizeof(struct nsi_ip_interface_static) };
static const NSI_ROW_SIZES NetioIp4UnicastSizes =
    { sizeof(struct nsi_ipv4_unicast_key), sizeof(struct nsi_ip_unicast_rw), sizeof(struct nsi_ip_unicast_dynamic), sizeof(struct nsi_ip_unicast_static) };
static const NSI_ROW_SIZES NetioIp6UnicastSizes =
    { sizeof(struct nsi_ipv6_unicast_key), sizeof(struct nsi_ip_unicast_rw), sizeof(struct nsi_ip_unicast_dynamic), sizeof(struct nsi_ip_unicast_static) };
static const NSI_ROW_SIZES NetioIp4ForwardSizes =
    { sizeof(struct nsi_ipv4_forward_key), sizeof(struct nsi_ip_forward_rw), sizeof(struct nsi_ipv4_forward_dynamic), sizeof(struct nsi_ip_forward_static) };
static const NSI_ROW_SIZES NetioIp6ForwardSizes =
    { sizeof(struct nsi_ipv6_forward_key), sizeof(struct nsi_ip_forward_rw), sizeof(struct nsi_ipv6_forward_dynamic), sizeof(struct nsi_ip_forward_static) };

static
VOID
NetioNsiFree(
    _Inout_ PNETIO_NSI_ROWS Rows)
{
    if (Rows->Memory != NULL)
        ExFreePoolWithTag(Rows->Memory, NETIO_IPHLP_TAG);
    RtlZeroMemory(Rows, sizeof(*Rows));
}

/* Enumerates a whole table; the provider reports the row count it has, so a table that grows
 * between the two calls is asked again with room for the new count. */
static
NTSTATUS
NetioNsiEnumerate(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ const NSI_ROW_SIZES *Sizes,
    _Out_ PNETIO_NSI_ROWS Rows)
{
    NSI_ENUMERATE_REQUEST Request;
    ULONG Capacity = 0, Attempt, Row;
    NTSTATUS Status;
    PUCHAR Memory;

    PAGED_CODE();
    RtlZeroMemory(Rows, sizeof(*Rows));
    Row = Sizes->Key + Sizes->Rw + Sizes->Dynamic + Sizes->Static;

    RtlZeroMemory(&Request, sizeof(Request));
    Status = NsiEnumerateAllParametersKm(Module, Table, Sizes, &Request);
    if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW && Status != STATUS_MORE_ENTRIES)
        return Status;

    for (Attempt = 0; Attempt < 8; Attempt++)
    {
        Capacity = Request.Count + 4;
        if (Capacity > MAXULONG / Row)
            return STATUS_INTEGER_OVERFLOW;
        Memory = ExAllocatePoolZero(PagedPool, (SIZE_T)Capacity * Row, NETIO_IPHLP_TAG);
        if (Memory == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        RtlZeroMemory(&Request, sizeof(Request));
        Request.KeyData = Memory;
        Request.RwData = Sizes->Rw ? Memory + (SIZE_T)Capacity * Sizes->Key : NULL;
        Request.DynamicData = Sizes->Dynamic ? Memory + (SIZE_T)Capacity * (Sizes->Key + Sizes->Rw) : NULL;
        Request.StaticData = Sizes->Static ? Memory + (SIZE_T)Capacity * (Sizes->Key + Sizes->Rw + Sizes->Dynamic) : NULL;
        Request.Count = Capacity;
        Status = NsiEnumerateAllParametersKm(Module, Table, Sizes, &Request);
        if (Request.Count <= Capacity && NT_SUCCESS(Status))
        {
            Rows->Count = Request.Count;
            Rows->Memory = Memory;
            Rows->Keys = Memory;
            Rows->Rw = Request.RwData;
            Rows->Dynamic = Request.DynamicData;
            Rows->Static = Request.StaticData;
            return STATUS_SUCCESS;
        }
        ExFreePoolWithTag(Memory, NETIO_IPHLP_TAG);
        if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW && Status != STATUS_MORE_ENTRIES)
            return Status;
    }
    return STATUS_BUFFER_OVERFLOW;
}

static
VOID
NetioCopyCountedString(
    _Out_writes_(IF_MAX_STRING_SIZE + 1) PWCHAR Target,
    _In_ const IF_COUNTED_STRING *Source)
{
    ULONG Chars = min(Source->Length / sizeof(WCHAR), IF_MAX_STRING_SIZE);

    RtlCopyMemory(Target, Source->String, Chars * sizeof(WCHAR));
    Target[Chars] = UNICODE_NULL;
}

static
VOID
NetioFillIfRow(
    _In_ const NET_LUID *Luid,
    _In_ const struct nsi_ndis_ifinfo_rw *Rw,
    _In_ const struct nsi_ndis_ifinfo_dynamic *Dynamic,
    _In_ const struct nsi_ndis_ifinfo_static *Static,
    _Out_ PMIB_IF_ROW2 Row)
{
    RtlZeroMemory(Row, sizeof(*Row));
    Row->InterfaceLuid = *Luid;
    Row->InterfaceIndex = Static->if_index;
    Row->InterfaceGuid = Static->if_guid;
    NetioCopyCountedString(Row->Alias, &Rw->alias);
    NetioCopyCountedString(Row->Description, &Static->descr);
    Row->PhysicalAddressLength = min(Rw->phys_addr.Length, IF_MAX_PHYS_ADDRESS_LENGTH);
    RtlCopyMemory(Row->PhysicalAddress, Rw->phys_addr.Address, Row->PhysicalAddressLength);
    RtlCopyMemory(Row->PermanentPhysicalAddress, Static->perm_phys_addr.Address,
                  min(Static->perm_phys_addr.Length, IF_MAX_PHYS_ADDRESS_LENGTH));
    Row->Mtu = Dynamic->mtu;
    Row->Type = Static->type;
    Row->MediaType = (NDIS_MEDIUM)Static->media_type;
    Row->PhysicalMediumType = (NDIS_PHYSICAL_MEDIUM)Static->phys_medium_type;
    Row->AccessType = (NET_IF_ACCESS_TYPE)Static->access_type;
    Row->DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    Row->InterfaceAndOperStatusFlags.HardwareInterface = Static->flags.hw;
    Row->InterfaceAndOperStatusFlags.FilterInterface = Static->flags.filter;
    Row->InterfaceAndOperStatusFlags.ConnectorPresent = Static->conn_present != 0;
    Row->InterfaceAndOperStatusFlags.NotMediaConnected = Dynamic->flags.not_media_conn;
    Row->OperStatus = (IF_OPER_STATUS)Dynamic->oper_status;
    Row->AdminStatus = (NET_IF_ADMIN_STATUS)Rw->admin_status;
    Row->MediaConnectState = (NET_IF_MEDIA_CONNECT_STATE)Dynamic->media_conn_state;
    Row->NetworkGuid = Rw->network_guid;
    Row->ConnectionType = (NET_IF_CONNECTION_TYPE)Static->conn_type;
    Row->TransmitLinkSpeed = Dynamic->xmit_speed;
    Row->ReceiveLinkSpeed = Dynamic->rcv_speed;
    Row->InOctets = Dynamic->in_octets;
    Row->InUcastPkts = Dynamic->in_ucast_pkts;
    Row->InNUcastPkts = Dynamic->in_mcast_pkts + Dynamic->in_bcast_pkts;
    Row->InDiscards = Dynamic->in_discards;
    Row->InErrors = Dynamic->in_errors;
    Row->InUcastOctets = Dynamic->in_ucast_octs;
    Row->InMulticastOctets = Dynamic->in_mcast_octs;
    Row->InBroadcastOctets = Dynamic->in_bcast_octs;
    Row->OutOctets = Dynamic->out_octets;
    Row->OutUcastPkts = Dynamic->out_ucast_pkts;
    Row->OutNUcastPkts = Dynamic->out_mcast_pkts + Dynamic->out_bcast_pkts;
    Row->OutDiscards = Dynamic->out_discards;
    Row->OutErrors = Dynamic->out_errors;
    Row->OutUcastOctets = Dynamic->out_ucast_octs;
    Row->OutMulticastOctets = Dynamic->out_mcast_octs;
    Row->OutBroadcastOctets = Dynamic->out_bcast_octs;
}

static
VOID
NetioFillIpInterfaceRow(
    _In_ ADDRESS_FAMILY Family,
    _In_ const struct nsi_ip_interface_key *Key,
    _In_ const struct nsi_ip_interface_rw *Rw,
    _In_ const struct nsi_ip_interface_dynamic *Dynamic,
    _Out_ PMIB_IPINTERFACE_ROW Row)
{
    RtlZeroMemory(Row, sizeof(*Row));
    Row->Family = Family;
    Row->InterfaceLuid = Key->luid;
    Row->InterfaceIndex = Dynamic->if_index;
    Row->RouterDiscoveryBehavior = (NL_ROUTER_DISCOVERY_BEHAVIOR)Rw->router_discovery_behaviour;
    Row->DadTransmits = Rw->dad_transmits;
    Row->BaseReachableTime = Rw->base_reachable_time;
    Row->RetransmitTime = Rw->retransmit_time;
    Row->PathMtuDiscoveryTimeout = Rw->path_mtu_discovery_timeout;
    Row->LinkLocalAddressBehavior = (NL_LINK_LOCAL_ADDRESS_BEHAVIOR)Rw->link_local_address_behavior;
    Row->LinkLocalAddressTimeout = Rw->link_local_address_timeout;
    RtlCopyMemory(Row->ZoneIndices, Rw->zone_indices, sizeof(Row->ZoneIndices));
    Row->SitePrefixLength = Rw->site_prefix_len;
    Row->Metric = Rw->metric;
    Row->NlMtu = Rw->mtu;
    Row->Connected = Dynamic->connected != 0;
    Row->SupportsWakeUpPatterns = Dynamic->supports_wakeup_patterns != 0;
    Row->ReachableTime = Dynamic->reachable_time;
    Row->TransmitOffload = Dynamic->transmit_offload;
}

static
VOID
NetioFillUnicastRow(
    _In_ ADDRESS_FAMILY Family,
    _In_ const VOID *Key,
    _In_ const struct nsi_ip_unicast_rw *Rw,
    _In_ const struct nsi_ip_unicast_dynamic *Dynamic,
    _In_ const struct nsi_ip_unicast_static *Static,
    _Out_ PMIB_UNICASTIPADDRESS_ROW Row)
{
    RtlZeroMemory(Row, sizeof(*Row));
    if (Family == AF_INET)
    {
        const struct nsi_ipv4_unicast_key *Key4 = Key;

        Row->Address.Ipv4.sin_family = AF_INET;
        Row->Address.Ipv4.sin_addr = Key4->addr;
        Row->InterfaceLuid = Key4->luid;
    }
    else
    {
        const struct nsi_ipv6_unicast_key *Key6 = Key;

        Row->Address.Ipv6.sin6_family = AF_INET6;
        Row->Address.Ipv6.sin6_addr = Key6->addr;
        Row->Address.Ipv6.sin6_scope_id = Dynamic->scope_id;
        Row->InterfaceLuid = Key6->luid;
    }
    if (!NT_SUCCESS(ConvertInterfaceLuidToIndex(&Row->InterfaceLuid, &Row->InterfaceIndex)))
        Row->InterfaceIndex = 0;
    Row->PrefixOrigin = (NL_PREFIX_ORIGIN)Rw->prefix_origin;
    Row->SuffixOrigin = (NL_SUFFIX_ORIGIN)Rw->suffix_origin;
    Row->ValidLifetime = Rw->valid_lifetime;
    Row->PreferredLifetime = Rw->preferred_lifetime;
    Row->OnLinkPrefixLength = (UINT8)Rw->on_link_prefix;
    Row->DadState = (NL_DAD_STATE)Dynamic->dad_state;
    Row->ScopeId.Value = Dynamic->scope_id;
    Row->CreationTimeStamp.QuadPart = (LONGLONG)Static->creation_time;
}

static
VOID
NetioFillRouteRow(
    _In_ ADDRESS_FAMILY Family,
    _In_ const VOID *Key,
    _In_ const struct nsi_ip_forward_rw *Rw,
    _In_ const VOID *Dynamic,
    _In_ const struct nsi_ip_forward_static *Static,
    _Out_ PMIB_IPFORWARD_ROW2 Row)
{
    RtlZeroMemory(Row, sizeof(*Row));
    if (Family == AF_INET)
    {
        const struct nsi_ipv4_forward_key *Key4 = Key;

        Row->InterfaceLuid = Key4->luid;
        Row->DestinationPrefix.Prefix.Ipv4.sin_family = AF_INET;
        Row->DestinationPrefix.Prefix.Ipv4.sin_addr = Key4->prefix;
        Row->DestinationPrefix.PrefixLength = Key4->prefix_len;
        Row->NextHop.Ipv4.sin_family = AF_INET;
        Row->NextHop.Ipv4.sin_addr = Key4->next_hop;
        Row->Age = ((const struct nsi_ipv4_forward_dynamic *)Dynamic)->age;
    }
    else
    {
        const struct nsi_ipv6_forward_key *Key6 = Key;

        Row->InterfaceLuid = Key6->luid;
        Row->DestinationPrefix.Prefix.Ipv6.sin6_family = AF_INET6;
        Row->DestinationPrefix.Prefix.Ipv6.sin6_addr = Key6->prefix;
        Row->DestinationPrefix.PrefixLength = Key6->prefix_len;
        Row->NextHop.Ipv6.sin6_family = AF_INET6;
        Row->NextHop.Ipv6.sin6_addr = Key6->next_hop;
        Row->Age = ((const struct nsi_ipv6_forward_dynamic *)Dynamic)->age;
    }
    Row->InterfaceIndex = Static->if_index;
    Row->SitePrefixLength = (UCHAR)Rw->site_prefix_len;
    Row->ValidLifetime = Rw->valid_lifetime;
    Row->PreferredLifetime = Rw->preferred_lifetime;
    Row->Metric = Rw->metric;
    Row->Protocol = (NL_ROUTE_PROTOCOL)Rw->protocol;
    Row->Loopback = Rw->loopback != 0;
    Row->AutoconfigureAddress = Rw->autoconf != 0;
    Row->Publish = Rw->publish != 0;
    Row->Immortal = Rw->immortal != 0;
    Row->Origin = (NL_ROUTE_ORIGIN)Static->origin;
}

static
SIZE_T
NetioMibRowSize(
    _In_ NETIO_MIB_KIND Kind)
{
    switch (Kind)
    {
        case NetioMibInterface: return sizeof(MIB_IPINTERFACE_ROW);
        case NetioMibUnicast: return sizeof(MIB_UNICASTIPADDRESS_ROW);
        default: return sizeof(MIB_IPFORWARD_ROW2);
    }
}

/* Reads one family of one kind as MIB rows into a paged array */
static
NTSTATUS
NetioMibRead(
    _In_ NETIO_MIB_KIND Kind,
    _In_ ADDRESS_FAMILY Family,
    _In_ POOL_TYPE Pool,
    _In_ ULONG Tag,
    _Outptr_result_buffer_maybenull_(*Count) PVOID *Rows,
    _Out_ PULONG Count)
{
    const NPI_MODULEID *Module = Family == AF_INET ? &NPI_MS_IPV4_MODULEID : &NPI_MS_IPV6_MODULEID;
    const NSI_ROW_SIZES *Sizes;
    NETIO_NSI_ROWS Raw;
    ULONG Table, i;
    SIZE_T RowSize = NetioMibRowSize(Kind);
    PUCHAR Out;
    NTSTATUS Status;

    *Rows = NULL;
    *Count = 0;
    switch (Kind)
    {
        case NetioMibInterface:
            Table = NSI_IP_INTERFACE_TABLE;
            Sizes = &NetioIpInterfaceSizes;
            break;
        case NetioMibUnicast:
            Table = NSI_IP_UNICAST_TABLE;
            Sizes = Family == AF_INET ? &NetioIp4UnicastSizes : &NetioIp6UnicastSizes;
            break;
        default:
            Table = NSI_IP_FORWARD_TABLE;
            Sizes = Family == AF_INET ? &NetioIp4ForwardSizes : &NetioIp6ForwardSizes;
            break;
    }

    Status = NetioNsiEnumerate(Module, Table, Sizes, &Raw);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Raw.Count == 0)
    {
        NetioNsiFree(&Raw);
        return STATUS_SUCCESS;
    }
    Out = ExAllocatePoolZero(Pool, Raw.Count * RowSize, Tag);
    if (Out == NULL)
    {
        NetioNsiFree(&Raw);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    for (i = 0; i < Raw.Count; i++)
    {
        const VOID *Key = Raw.Keys + (SIZE_T)i * Sizes->Key;
        const VOID *Rw = Raw.Rw + (SIZE_T)i * Sizes->Rw;
        const VOID *Dynamic = Raw.Dynamic + (SIZE_T)i * Sizes->Dynamic;
        const VOID *Static = Raw.Static ? Raw.Static + (SIZE_T)i * Sizes->Static : NULL;

        switch (Kind)
        {
            case NetioMibInterface:
                NetioFillIpInterfaceRow(Family, Key, Rw, Dynamic, (PMIB_IPINTERFACE_ROW)(Out + i * RowSize));
                break;
            case NetioMibUnicast:
                NetioFillUnicastRow(Family, Key, Rw, Dynamic, Static, (PMIB_UNICASTIPADDRESS_ROW)(Out + i * RowSize));
                break;
            default:
                NetioFillRouteRow(Family, Key, Rw, Dynamic, Static, (PMIB_IPFORWARD_ROW2)(Out + i * RowSize));
                break;
        }
    }
    *Rows = Out;
    *Count = Raw.Count;
    NetioNsiFree(&Raw);
    return STATUS_SUCCESS;
}

/* A table of both families or one, laid out as the public MIB_*_TABLE: ULONG count, then rows
 * aligned as in the public structures. FreeMibTable releases it. */
static
NTSTATUS
NetioMibTable(
    _In_ NETIO_MIB_KIND Kind,
    _In_ ADDRESS_FAMILY Family,
    _In_ SIZE_T RowsOffset,
    _Outptr_ PVOID *Table)
{
    PVOID Rows[2] = { NULL, NULL };
    ULONG Count[2] = { 0, 0 }, Total;
    SIZE_T RowSize = NetioMibRowSize(Kind);
    ADDRESS_FAMILY Families[2] = { AF_INET, AF_INET6 };
    PUCHAR Out;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG i, Read = 0;

    *Table = NULL;
    if (Family != AF_UNSPEC && Family != AF_INET && Family != AF_INET6)
        return STATUS_INVALID_PARAMETER;
    for (i = 0; i < 2; i++)
    {
        NTSTATUS One;

        if (Family != AF_UNSPEC && Family != Families[i])
            continue;
        One = NetioMibRead(Kind, Families[i], PagedPool, NETIO_IPHLP_TAG, &Rows[i], &Count[i]);
        if (NT_SUCCESS(One))
            Read++;
        else
            Status = One;
    }
    /* AF_UNSPEC: a family whose stack is absent leaves the other's rows */
    if (Read == 0)
        return Status;
    Total = Count[0] + Count[1];
    Out = ExAllocatePoolZero(NonPagedPool, RowsOffset + max(Total, 1) * RowSize, NETIO_IPHLP_TAG);
    if (Out != NULL)
    {
        *(PULONG)Out = Total;
        if (Count[0])
            RtlCopyMemory(Out + RowsOffset, Rows[0], Count[0] * RowSize);
        if (Count[1])
            RtlCopyMemory(Out + RowsOffset + Count[0] * RowSize, Rows[1], Count[1] * RowSize);
        *Table = Out;
        Status = STATUS_SUCCESS;
    }
    else
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
    }
    for (i = 0; i < 2; i++)
        if (Rows[i] != NULL)
            ExFreePoolWithTag(Rows[i], NETIO_IPHLP_TAG);
    return Status;
}

typedef struct _NETIO_IFINFO
{
    struct nsi_ndis_ifinfo_rw Rw;
    struct nsi_ndis_ifinfo_dynamic Dynamic;
    struct nsi_ndis_ifinfo_static Static;
} NETIO_IFINFO, *PNETIO_IFINFO;

/* Finds an interface by LUID or, with a zero LUID, by index */
static
NTSTATUS
NetioFindIfInfo(
    _Inout_ PNET_LUID Luid,
    _In_ NET_IFINDEX Index,
    _Out_ PNETIO_IFINFO Info)
{
    NETIO_NSI_ROWS Raw;
    NTSTATUS Status;
    ULONG i;

    PAGED_CODE();
    if (Luid->Value != 0)
    {
        return NsiGetAllParametersKm(&NPI_MS_NDIS_MODULEID, NSI_NDIS_IFINFO_TABLE, &NetioIfInfoSizes, 0,
                                     Luid, sizeof(*Luid), &Info->Rw, &Info->Dynamic, &Info->Static);
    }
    if (Index == 0)
        return STATUS_INVALID_PARAMETER;
    Status = NetioNsiEnumerate(&NPI_MS_NDIS_MODULEID, NSI_NDIS_IFINFO_TABLE, &NetioIfInfoSizes, &Raw);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = STATUS_NOT_FOUND;
    for (i = 0; i < Raw.Count; i++)
    {
        const struct nsi_ndis_ifinfo_static *Static = (const VOID *)(Raw.Static + (SIZE_T)i * sizeof(*Static));

        if (Static->if_index != Index)
            continue;
        *Luid = ((const NET_LUID *)Raw.Keys)[i];
        RtlCopyMemory(&Info->Rw, Raw.Rw + (SIZE_T)i * sizeof(Info->Rw), sizeof(Info->Rw));
        RtlCopyMemory(&Info->Dynamic, Raw.Dynamic + (SIZE_T)i * sizeof(Info->Dynamic), sizeof(Info->Dynamic));
        Info->Static = *Static;
        Status = STATUS_SUCCESS;
        break;
    }
    NetioNsiFree(&Raw);
    return Status;
}

NTSTATUS
NTAPI
GetIfEntry2(
    _Inout_ PMIB_IF_ROW2 Row)
{
    PNETIO_IFINFO Info;
    NET_LUID Luid;
    NTSTATUS Status;

    if (Row == NULL)
        return STATUS_INVALID_PARAMETER;
    Luid = Row->InterfaceLuid;
    if (Luid.Value == 0 && Row->InterfaceIndex == 0)
        return STATUS_INVALID_PARAMETER;
    Info = ExAllocatePoolZero(PagedPool, sizeof(*Info), NETIO_IPHLP_TAG);
    if (Info == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = NetioFindIfInfo(&Luid, Row->InterfaceIndex, Info);
    if (NT_SUCCESS(Status))
        NetioFillIfRow(&Luid, &Info->Rw, &Info->Dynamic, &Info->Static, Row);
    ExFreePoolWithTag(Info, NETIO_IPHLP_TAG);
    return Status;
}

NTSTATUS
NTAPI
GetIfTable2(
    _Outptr_ PMIB_IF_TABLE2 *Table)
{
    NETIO_NSI_ROWS Raw;
    PMIB_IF_TABLE2 Out;
    NTSTATUS Status;
    ULONG i;

    if (Table == NULL)
        return STATUS_INVALID_PARAMETER;
    *Table = NULL;
    Status = NetioNsiEnumerate(&NPI_MS_NDIS_MODULEID, NSI_NDIS_IFINFO_TABLE, &NetioIfInfoSizes, &Raw);
    if (!NT_SUCCESS(Status))
        return Status;
    Out = ExAllocatePoolZero(NonPagedPool, FIELD_OFFSET(MIB_IF_TABLE2, Table) + max(Raw.Count, 1) * sizeof(MIB_IF_ROW2),
                             NETIO_IPHLP_TAG);
    if (Out == NULL)
    {
        NetioNsiFree(&Raw);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Out->NumEntries = Raw.Count;
    for (i = 0; i < Raw.Count; i++)
    {
        NetioFillIfRow((const NET_LUID *)Raw.Keys + i,
                       (const VOID *)(Raw.Rw + (SIZE_T)i * sizeof(struct nsi_ndis_ifinfo_rw)),
                       (const VOID *)(Raw.Dynamic + (SIZE_T)i * sizeof(struct nsi_ndis_ifinfo_dynamic)),
                       (const VOID *)(Raw.Static + (SIZE_T)i * sizeof(struct nsi_ndis_ifinfo_static)),
                       &Out->Table[i]);
    }
    NetioNsiFree(&Raw);
    *Table = Out;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
GetIpInterfaceTable(
    _In_ ADDRESS_FAMILY Family,
    _Outptr_ PMIB_IPINTERFACE_TABLE *Table)
{
    if (Table == NULL)
        return STATUS_INVALID_PARAMETER;
    return NetioMibTable(NetioMibInterface, Family, FIELD_OFFSET(MIB_IPINTERFACE_TABLE, Table), (PVOID *)Table);
}

NTSTATUS
NTAPI
GetIpInterfaceEntry(
    _Inout_ PMIB_IPINTERFACE_ROW Row)
{
    struct nsi_ip_interface_key Key;
    struct nsi_ip_interface_rw *Rw;
    struct nsi_ip_interface_dynamic Dynamic;
    struct nsi_ip_interface_static Static;
    NETIO_IFINFO *Info;
    NTSTATUS Status;

    if (Row == NULL || (Row->Family != AF_INET && Row->Family != AF_INET6))
        return STATUS_INVALID_PARAMETER;
    Key.luid = Row->InterfaceLuid;
    if (Key.luid.Value == 0)
    {
        if (Row->InterfaceIndex == 0)
            return STATUS_INVALID_PARAMETER;
        Info = ExAllocatePoolZero(PagedPool, sizeof(*Info), NETIO_IPHLP_TAG);
        if (Info == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        Status = NetioFindIfInfo(&Key.luid, Row->InterfaceIndex, Info);
        ExFreePoolWithTag(Info, NETIO_IPHLP_TAG);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    Rw = ExAllocatePoolZero(PagedPool, sizeof(*Rw), NETIO_IPHLP_TAG);
    if (Rw == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = NsiGetAllParametersKm(Row->Family == AF_INET ? &NPI_MS_IPV4_MODULEID : &NPI_MS_IPV6_MODULEID,
                                   NSI_IP_INTERFACE_TABLE, &NetioIpInterfaceSizes, 0, &Key, sizeof(Key),
                                   Rw, &Dynamic, &Static);
    if (NT_SUCCESS(Status))
        NetioFillIpInterfaceRow(Row->Family, &Key, Rw, &Dynamic, Row);
    ExFreePoolWithTag(Rw, NETIO_IPHLP_TAG);
    return Status;
}

NTSTATUS
NTAPI
GetUnicastIpAddressTable(
    _In_ ADDRESS_FAMILY Family,
    _Outptr_ PMIB_UNICASTIPADDRESS_TABLE *Table)
{
    if (Table == NULL)
        return STATUS_INVALID_PARAMETER;
    return NetioMibTable(NetioMibUnicast, Family, FIELD_OFFSET(MIB_UNICASTIPADDRESS_TABLE, Table), (PVOID *)Table);
}

NTSTATUS
NTAPI
GetUnicastIpAddressEntry(
    _Inout_ PMIB_UNICASTIPADDRESS_ROW Row)
{
    ADDRESS_FAMILY Family;
    PMIB_UNICASTIPADDRESS_ROW Rows;
    NET_LUID Luid;
    ULONG Count, i;
    NTSTATUS Status;

    if (Row == NULL)
        return STATUS_INVALID_PARAMETER;
    Family = Row->Address.si_family;
    if (Family != AF_INET && Family != AF_INET6)
        return STATUS_INVALID_PARAMETER;
    Luid = Row->InterfaceLuid;
    if (Luid.Value == 0 && Row->InterfaceIndex == 0)
        return STATUS_INVALID_PARAMETER;
    Status = NetioMibRead(NetioMibUnicast, Family, PagedPool, NETIO_IPHLP_TAG, (PVOID *)&Rows, &Count);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = STATUS_NOT_FOUND;
    for (i = 0; i < Count; i++)
    {
        if (Luid.Value != 0 ? Rows[i].InterfaceLuid.Value != Luid.Value : Rows[i].InterfaceIndex != Row->InterfaceIndex)
            continue;
        if (Family == AF_INET ? Rows[i].Address.Ipv4.sin_addr.s_addr != Row->Address.Ipv4.sin_addr.s_addr
                              : !RtlEqualMemory(&Rows[i].Address.Ipv6.sin6_addr, &Row->Address.Ipv6.sin6_addr, sizeof(IN6_ADDR)))
            continue;
        *Row = Rows[i];
        Status = STATUS_SUCCESS;
        break;
    }
    if (Rows != NULL)
        ExFreePoolWithTag(Rows, NETIO_IPHLP_TAG);
    return Status;
}

NTSTATUS
NTAPI
GetIpForwardTable2(
    _In_ ADDRESS_FAMILY Family,
    _Outptr_ PMIB_IPFORWARD_TABLE2 *Table)
{
    if (Table == NULL)
        return STATUS_INVALID_PARAMETER;
    return NetioMibTable(NetioMibRoute, Family, FIELD_OFFSET(MIB_IPFORWARD_TABLE2, Table), (PVOID *)Table);
}

/* ---- change notifications ---- */

static
BOOLEAN
NetioSameAddress(
    _In_ const SOCKADDR_INET *A,
    _In_ const SOCKADDR_INET *B)
{
    if (A->si_family != B->si_family)
        return FALSE;
    if (A->si_family == AF_INET)
        return A->Ipv4.sin_addr.s_addr == B->Ipv4.sin_addr.s_addr;
    return RtlEqualMemory(&A->Ipv6.sin6_addr, &B->Ipv6.sin6_addr, sizeof(IN6_ADDR));
}

static
BOOLEAN
NetioMibSameKey(
    _In_ NETIO_MIB_KIND Kind,
    _In_ const VOID *A,
    _In_ const VOID *B)
{
    switch (Kind)
    {
        case NetioMibInterface:
        {
            const MIB_IPINTERFACE_ROW *Ra = A, *Rb = B;
            return Ra->Family == Rb->Family && Ra->InterfaceLuid.Value == Rb->InterfaceLuid.Value;
        }
        case NetioMibUnicast:
        {
            const MIB_UNICASTIPADDRESS_ROW *Ra = A, *Rb = B;
            return Ra->InterfaceLuid.Value == Rb->InterfaceLuid.Value && NetioSameAddress(&Ra->Address, &Rb->Address);
        }
        default:
        {
            const MIB_IPFORWARD_ROW2 *Ra = A, *Rb = B;
            return Ra->InterfaceLuid.Value == Rb->InterfaceLuid.Value &&
                   Ra->DestinationPrefix.PrefixLength == Rb->DestinationPrefix.PrefixLength &&
                   NetioSameAddress(&Ra->DestinationPrefix.Prefix, &Rb->DestinationPrefix.Prefix) &&
                   NetioSameAddress(&Ra->NextHop, &Rb->NextHop);
        }
    }
}

/* Same parameters: the whole row but the fields that move without a change (route age,
 * interface reachable time, which is randomised per RFC 4861) */
static
BOOLEAN
NetioMibSameRow(
    _In_ NETIO_MIB_KIND Kind,
    _In_ const VOID *A,
    _In_ const VOID *B)
{
    union
    {
        MIB_IPINTERFACE_ROW If;
        MIB_UNICASTIPADDRESS_ROW Unicast;
        MIB_IPFORWARD_ROW2 Route;
    } Ca, Cb;
    SIZE_T Size = NetioMibRowSize(Kind);

    RtlCopyMemory(&Ca, A, Size);
    RtlCopyMemory(&Cb, B, Size);
    if (Kind == NetioMibRoute)
        Ca.Route.Age = Cb.Route.Age = 0;
    else if (Kind == NetioMibInterface)
        Ca.If.ReachableTime = Cb.If.ReachableTime = 0;
    return RtlEqualMemory(&Ca, &Cb, Size);
}

static
VOID
NetioMibCall(
    _In_ PNETIO_MIB_NOTIFIER Notifier,
    _In_opt_ const VOID *Row,
    _In_ MIB_NOTIFICATION_TYPE Type)
{
    union
    {
        MIB_IPINTERFACE_ROW If;
        MIB_UNICASTIPADDRESS_ROW Unicast;
        MIB_IPFORWARD_ROW2 Route;
    } Copy;
    PVOID Argument = NULL;

    if (Notifier->Cancelling)
        return;
    /* The client may change the row it is given (WireGuard fills an interface row in place) */
    if (Row != NULL)
    {
        RtlCopyMemory(&Copy, Row, NetioMibRowSize(Notifier->Kind));
        Argument = &Copy;
    }
    switch (Notifier->Kind)
    {
        case NetioMibInterface:
            ((PIPINTERFACE_CHANGE_CALLBACK)Notifier->Callback)(Notifier->CallerContext, Argument, Type);
            break;
        case NetioMibUnicast:
            ((PUNICAST_IPADDRESS_CHANGE_CALLBACK)Notifier->Callback)(Notifier->CallerContext, Argument, Type);
            break;
        default:
            ((PIPFORWARD_CHANGE_CALLBACK)Notifier->Callback)(Notifier->CallerContext, Argument, Type);
            break;
    }
}

/* Reads the table of one leg again and reports the differences with the copy it held */
static
VOID
NetioMibRefresh(
    _In_ PNETIO_MIB_NOTIFIER Notifier,
    _In_ PNETIO_MIB_LEG Leg)
{
    PUCHAR New, Old = Leg->Rows;
    ULONG NewCount, OldCount = Leg->Count, i, j;
    SIZE_T Size = NetioMibRowSize(Notifier->Kind);

    if (!NT_SUCCESS(NetioMibRead(Notifier->Kind, Leg->Family, PagedPool, NETIO_MIB_TAG, (PVOID *)&New, &NewCount)))
        return; /* keep the old copy: the next change compares against it */

    for (i = 0; i < OldCount; i++)
    {
        for (j = 0; j < NewCount; j++)
            if (NetioMibSameKey(Notifier->Kind, Old + i * Size, New + j * Size))
                break;
        if (j == NewCount)
            NetioMibCall(Notifier, Old + i * Size, MibDeleteInstance);
        else if (!NetioMibSameRow(Notifier->Kind, Old + i * Size, New + j * Size))
            NetioMibCall(Notifier, New + j * Size, MibParameterNotification);
    }
    for (j = 0; j < NewCount; j++)
    {
        for (i = 0; i < OldCount; i++)
            if (NetioMibSameKey(Notifier->Kind, Old + i * Size, New + j * Size))
                break;
        if (i == OldCount)
            NetioMibCall(Notifier, New + j * Size, MibAddInstance);
    }

    Leg->Rows = New;
    Leg->Count = NewCount;
    if (Old != NULL)
        ExFreePoolWithTag(Old, NETIO_MIB_TAG);
}

static
BOOLEAN
NetioMibIdleLocked(
    _In_ PNETIO_MIB_NOTIFIER Notifier)
{
    return !Notifier->WorkQueued && !Notifier->Leg[0].Pending && !Notifier->Leg[1].Pending;
}

static IO_COMPLETION_ROUTINE NetioMibChangeComplete;

static
NTSTATUS
NTAPI
NetioMibChangeComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_reads_opt_(_Inexpressible_("varies")) PVOID Context)
{
    PNETIO_MIB_LEG Leg = Context;
    PNETIO_MIB_NOTIFIER Notifier = Leg->Owner;
    BOOLEAN Queue = FALSE, Idle = FALSE;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(DeviceObject);

    KeAcquireSpinLock(&Notifier->Lock, &OldIrql);
    Leg->Pending = FALSE;
    if (!Notifier->Cancelling && NT_SUCCESS(Irp->IoStatus.Status))
    {
        Notifier->Dirty |= 1u << (Leg == &Notifier->Leg[1]);
        if (!Notifier->WorkQueued)
            Notifier->WorkQueued = Queue = TRUE;
    }
    /* A request cancelled because its provider went away is not queued again */
    Idle = Notifier->Cancelling && NetioMibIdleLocked(Notifier);
    KeReleaseSpinLock(&Notifier->Lock, OldIrql);

    if (Queue)
        ExQueueWorkItem(&Notifier->Work, DelayedWorkQueue);

    /* Last, and nothing below may touch the notifier or the leg: the thread
     * this wakes frees both as soon as it runs, and it runs on another
     * processor while this one is still here. */
    if (Idle)
        KeSetEvent(&Notifier->Idle, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

/* Queues the change request of one leg; the IRP is idle and owned by the notifier */
static
NTSTATUS
NetioMibArm(
    _In_ PNETIO_MIB_NOTIFIER Notifier,
    _In_ PNETIO_MIB_LEG Leg)
{
    const NPI_MODULEID *Module = Leg->Family == AF_INET ? &NPI_MS_IPV4_MODULEID : &NPI_MS_IPV6_MODULEID;
    ULONG Table;
    BOOLEAN Idle;
    KIRQL OldIrql;
    NTSTATUS Status;

    switch (Notifier->Kind)
    {
        case NetioMibInterface: Table = NSI_IP_INTERFACE_TABLE; break;
        case NetioMibUnicast: Table = NSI_IP_UNICAST_TABLE; break;
        default: Table = NSI_IP_FORWARD_TABLE; break;
    }

    IoReuseIrp(Leg->Irp, STATUS_PENDING);
    IoSetCompletionRoutine(Leg->Irp, NetioMibChangeComplete, Leg, TRUE, TRUE, TRUE);
    IoSetNextIrpStackLocation(Leg->Irp);

    KeAcquireSpinLock(&Notifier->Lock, &OldIrql);
    if (Notifier->Cancelling)
    {
        KeReleaseSpinLock(&Notifier->Lock, OldIrql);
        return STATUS_CANCELLED;
    }
    Leg->Pending = TRUE;
    KeReleaseSpinLock(&Notifier->Lock, OldIrql);

    /* A cancel that runs before the request is queued marks the IRP; the queue sees the mark */
    Status = NsiRequestChangeNotificationKm(Module, Table, Leg->Irp);
    if (Status == STATUS_PENDING)
        return STATUS_SUCCESS;

    KeAcquireSpinLock(&Notifier->Lock, &OldIrql);
    Leg->Pending = FALSE;
    Idle = Notifier->Cancelling && NetioMibIdleLocked(Notifier);
    KeReleaseSpinLock(&Notifier->Lock, OldIrql);

    /* As in the completion routine: the notifier is gone once this returns. */
    if (Idle)
        KeSetEvent(&Notifier->Idle, IO_NO_INCREMENT, FALSE);
    return NT_SUCCESS(Status) ? STATUS_UNSUCCESSFUL : Status;
}

static WORKER_THREAD_ROUTINE NetioMibWorker;

static
VOID
NTAPI
NetioMibWorker(
    _In_ PVOID Context)
{
    PNETIO_MIB_NOTIFIER Notifier = Context;
    ULONG Dirty, i;
    BOOLEAN Initial;
    KIRQL OldIrql;

    for (;;)
    {
        KeAcquireSpinLock(&Notifier->Lock, &OldIrql);
        Dirty = Notifier->Dirty;
        Initial = Notifier->InitialPending;
        Notifier->Dirty = 0;
        Notifier->InitialPending = FALSE;
        if (Notifier->Cancelling || (Dirty == 0 && !Initial))
        {
            BOOLEAN Idle;

            Notifier->WorkQueued = FALSE;
            Idle = Notifier->Cancelling && NetioMibIdleLocked(Notifier);
            KeReleaseSpinLock(&Notifier->Lock, OldIrql);

            /* As in the completion routine: nothing below may touch the
             * notifier, and this is the last statement of the work item. */
            if (Idle)
                KeSetEvent(&Notifier->Idle, IO_NO_INCREMENT, FALSE);
            return;
        }
        KeReleaseSpinLock(&Notifier->Lock, OldIrql);

        if (Initial)
            NetioMibCall(Notifier, NULL, MibInitialNotification);
        for (i = 0; i < 2; i++)
        {
            if (!(Dirty & (1u << i)))
                continue;
            /* Queue the next request before reading, so a change made while reading is not lost */
            NetioMibArm(Notifier, &Notifier->Leg[i]);
            NetioMibRefresh(Notifier, &Notifier->Leg[i]);
        }
    }
}

static
VOID
NetioMibFree(
    _In_ PNETIO_MIB_NOTIFIER Notifier)
{
    ULONG i;

    for (i = 0; i < 2; i++)
    {
        if (Notifier->Leg[i].Irp != NULL)
            IoFreeIrp(Notifier->Leg[i].Irp);
        if (Notifier->Leg[i].Rows != NULL)
            ExFreePoolWithTag(Notifier->Leg[i].Rows, NETIO_MIB_TAG);
    }
    ExFreePoolWithTag(Notifier, NETIO_MIB_TAG);
}

/* Stops a notifier and waits until no callback runs and none can start */
static
VOID
NetioMibStop(
    _In_ PNETIO_MIB_NOTIFIER Notifier)
{
    PIRP Cancel[2] = { NULL, NULL };
    KIRQL OldIrql;
    ULONG i;

    KeAcquireSpinLock(&Notifier->Lock, &OldIrql);
    Notifier->Cancelling = TRUE;
    for (i = 0; i < 2; i++)
        if (Notifier->Leg[i].Pending)
            Cancel[i] = Notifier->Leg[i].Irp;
    if (NetioMibIdleLocked(Notifier))
        KeSetEvent(&Notifier->Idle, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&Notifier->Lock, OldIrql);

    for (i = 0; i < 2; i++)
        if (Cancel[i] != NULL)
            IoCancelIrp(Cancel[i]);
    KeWaitForSingleObject(&Notifier->Idle, Executive, KernelMode, FALSE, NULL);
}

static
NTSTATUS
NetioMibRegister(
    _In_ NETIO_MIB_KIND Kind,
    _In_ ADDRESS_FAMILY Family,
    _In_ PVOID Callback,
    _In_opt_ PVOID CallerContext,
    _In_ BOOLEAN InitialNotification,
    _Inout_ HANDLE *NotificationHandle)
{
    static const ADDRESS_FAMILY Families[2] = { AF_INET, AF_INET6 };
    PNETIO_MIB_NOTIFIER Notifier;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG i, Armed = 0;
    KIRQL OldIrql;

    if (Callback == NULL || NotificationHandle == NULL)
        return STATUS_INVALID_PARAMETER;
    if (Family != AF_UNSPEC && Family != AF_INET && Family != AF_INET6)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    *NotificationHandle = NULL;

    Notifier = ExAllocatePoolZero(NonPagedPool, sizeof(*Notifier), NETIO_MIB_TAG);
    if (Notifier == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Notifier->Kind = Kind;
    Notifier->Callback = Callback;
    Notifier->CallerContext = CallerContext;
    KeInitializeSpinLock(&Notifier->Lock);
    KeInitializeEvent(&Notifier->Idle, NotificationEvent, FALSE);
    ExInitializeWorkItem(&Notifier->Work, NetioMibWorker, Notifier);
    for (i = 0; i < 2; i++)
    {
        Notifier->Leg[i].Owner = Notifier;
        Notifier->Leg[i].Family = Families[i];
        Notifier->Leg[i].Used = Family == AF_UNSPEC || Family == Families[i];
        if (!Notifier->Leg[i].Used)
            continue;
        Notifier->Leg[i].Irp = IoAllocateIrp(1, FALSE);
        if (Notifier->Leg[i].Irp == NULL)
        {
            NetioMibFree(Notifier);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    /* Arm first, then read: a change between the two completes the request and is read again */
    for (i = 0; i < 2; i++)
    {
        NTSTATUS One;

        if (!Notifier->Leg[i].Used)
            continue;
        One = NetioMibArm(Notifier, &Notifier->Leg[i]);
        if (NT_SUCCESS(One))
            One = NetioMibRead(Kind, Notifier->Leg[i].Family, PagedPool, NETIO_MIB_TAG,
                               &Notifier->Leg[i].Rows, &Notifier->Leg[i].Count);
        if (NT_SUCCESS(One))
            Armed++;
        else if (Family != AF_UNSPEC)
            Status = One;
        else if (Status == STATUS_SUCCESS)
            Status = One;
    }
    /* AF_UNSPEC is served when at least one family has a stack; a named family needs its own */
    if ((Family == AF_UNSPEC && Armed == 0) || (Family != AF_UNSPEC && !NT_SUCCESS(Status)))
    {
        NetioMibStop(Notifier);
        NetioMibFree(Notifier);
        return NT_SUCCESS(Status) ? STATUS_NOT_FOUND : Status;
    }

    KeAcquireSpinLock(&NetioMibListLock, &OldIrql);
    InsertTailList(&NetioMibNotifiers, &Notifier->Link);
    KeReleaseSpinLock(&NetioMibListLock, OldIrql);

    if (InitialNotification)
    {
        BOOLEAN Queue = FALSE;

        KeAcquireSpinLock(&Notifier->Lock, &OldIrql);
        Notifier->InitialPending = TRUE;
        if (!Notifier->WorkQueued)
            Notifier->WorkQueued = Queue = TRUE;
        KeReleaseSpinLock(&Notifier->Lock, OldIrql);
        if (Queue)
            ExQueueWorkItem(&Notifier->Work, DelayedWorkQueue);
    }
    *NotificationHandle = Notifier;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NotifyIpInterfaceChange(
    _In_ ADDRESS_FAMILY Family,
    _In_ PIPINTERFACE_CHANGE_CALLBACK Callback,
    _In_opt_ PVOID CallerContext,
    _In_ BOOLEAN InitialNotification,
    _Inout_ HANDLE *NotificationHandle)
{
    return NetioMibRegister(NetioMibInterface, Family, (PVOID)Callback, CallerContext, InitialNotification,
                            NotificationHandle);
}

NTSTATUS
NTAPI
NotifyUnicastIpAddressChange(
    _In_ ADDRESS_FAMILY Family,
    _In_ PUNICAST_IPADDRESS_CHANGE_CALLBACK Callback,
    _In_opt_ PVOID CallerContext,
    _In_ BOOLEAN InitialNotification,
    _Inout_ HANDLE *NotificationHandle)
{
    return NetioMibRegister(NetioMibUnicast, Family, (PVOID)Callback, CallerContext, InitialNotification,
                            NotificationHandle);
}

NTSTATUS
NTAPI
NotifyRouteChange2(
    _In_ ADDRESS_FAMILY Family,
    _In_ PIPFORWARD_CHANGE_CALLBACK Callback,
    _In_opt_ PVOID CallerContext,
    _In_ BOOLEAN InitialNotification,
    _Inout_ HANDLE *NotificationHandle)
{
    return NetioMibRegister(NetioMibRoute, Family, (PVOID)Callback, CallerContext, InitialNotification,
                            NotificationHandle);
}

NTSTATUS
NTAPI
CancelMibChangeNotify2(
    _In_ HANDLE NotificationHandle)
{
    PNETIO_MIB_NOTIFIER Notifier = NULL;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    if (NotificationHandle == NULL)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;

    KeAcquireSpinLock(&NetioMibListLock, &OldIrql);
    for (Entry = NetioMibNotifiers.Flink; Entry != &NetioMibNotifiers; Entry = Entry->Flink)
    {
        if (CONTAINING_RECORD(Entry, NETIO_MIB_NOTIFIER, Link) == NotificationHandle)
        {
            Notifier = NotificationHandle;
            RemoveEntryList(Entry);
            break;
        }
    }
    KeReleaseSpinLock(&NetioMibListLock, OldIrql);
    if (Notifier == NULL)
        return STATUS_INVALID_HANDLE;

    NetioMibStop(Notifier);
    NetioMibFree(Notifier);
    return STATUS_SUCCESS;
}
