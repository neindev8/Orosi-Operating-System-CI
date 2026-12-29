/*
 * PROJECT:     LiberNT NetAdapterCx
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Packet Monitor client interface used by NetAdapterCx
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif193.001@gmail.com>
 */

#pragma once

#include <netiodef.h>
#include <netioddk.h>
#include <pktmonloc.h>


DECLARE_HANDLE(PKTMON_COMPONENT_HANDLE);
DECLARE_HANDLE(PKTMON_LOWEREDGE_HANDLE);

#define PKTMON_EDGE_LOWER L"Lower"

typedef enum _PKTMON_COMPONENT_TYPE
{
    PktMonComp_Ndis = 1,
    PktMonComp_Miniport = 2,
    PktMonComp_Filter = 3,
    PktMonComp_Protocol = 4,
    PktMonComp_VmsVmNic = 5,
    PktMonComp_VmsMiniport = 6,
    PktMonComp_VmsExtMiniport = 7,
    PktMonComp_VmsProtocolNic = 8,
    PktMonComp_NetVsc = 9,
    PktMonComp_HTTP = 10,
    PktMonComp_IpInterface = 11,
    PktMonComp_Slbmux = 12,
    PktMonComp_Ipsec = 13,
    PktMonComp_NetCx = 14,
    PktMonComp_HTTPMessage = 15,
} PKTMON_COMPONENT_TYPE;

typedef enum _PKTMON_DIRECTION
{
    PktMonDir_In = 1,
    PktMonDir_Out = 2,
} PKTMON_DIRECTION;

typedef enum _PKTMON_DIRECTION_TAG
{
    PktMonDirTag_Unspecified = 0,
    PktMonDirTag_In = 1,
    PktMonDirTag_Out = 2,
    PktMonDirTag_Rx = 3,
    PktMonDirTag_Tx = 4,
    PktMonDirTag_Ingress = 5,
    PktMonDirTag_Egress = 6,
} PKTMON_DIRECTION_TAG;

typedef enum _PKTMON_PACKET_TYPE
{
    PktMonPayload_Unknown = 0,
    PktMonPayload_Ethernet = 1,
    PktMonPayload_WiFi = 2,
    PktMonPayload_IP = 3,
    PktMonPayload_HTTP = 4,
    PktMonPayload_TCP = 5,
    PktMonPayload_UDP = 6,
    PktMonPayload_ARP = 7,
    PktMonPayload_ICMP = 8,
    PktMonPayload_ESP = 9,
    PktMonPayload_AH = 10,
    PktMonPayload_L4Payload = 11,
} PKTMON_PACKET_TYPE;

typedef enum _PKTMON_COMP_PROPERTY_ID
{
    PktMonCompProp_IfIndex = 1,
    PktMonCompProp_MiniportIfIndex = 2,
    PktMonCompProp_LowerIfIndex = 3,
    PktMonCompProp_IfGuid = 4,
    PktMonCompProp_NdisMedium = 5,
    PktMonCompProp_PhysAddress = 6,
    PktMonCompProp_EtherType = 7,
    PktMonCompProp_OptDataPath = 8,
    PktMonCompProp_NdisObject = 9,
    PktMonCompProp_VMSwitchName = 10,
    PktMonCompProp_VmsExtIfIndex = 11,
    PktMonCompProp_LowestIfIndex = 12,
    PktMonCompProp_IpAddress = 13,
    PktMonCompProp_IpIfIndex = 14,
    PktMonCompProp_Vsid = 15,
    PktMonCompProp_Vlan = 16,
    PktMonCompProp_CompartmentId = 17,
    PktMonCompProp_Max = 18,
} PKTMON_COMP_PROPERTY_ID;

typedef enum _PKTMON_DROP_REASON
{
    PktMonDrop_Unknown = 0,
    PktMonDrop_NetCx_NetPacketLayoutParseFailure = 1501,
    PktMonDrop_NetCx_SoftwareChecksumFailure = 1502,
    PktMonDrop_NetCx_NicQueueStop = 1503,
    PktMonDrop_NetCx_InvalidNetBufferLength = 1504,
    PktMonDrop_NetCx_LSOFailure = 1505,
    PktMonDrop_NetCx_USOFailure = 1506,
    PktMonDrop_NetCx_BufferBounceFailureAndPacketIgnore = 1507,
} PKTMON_DROP_REASON;

typedef struct _PKTMON_COMPONENT_CONTEXT
{
    LIST_ENTRY ListLink;
    LIST_ENTRY EdgeList;
    LONG EdgeCount;
    void * CompHandle;
    PKTMON_COMPONENT_TYPE CompType;
    PKTMON_PACKET_TYPE PacketType;
    int FlowEnabled : 1;
    int DropEnabled : 1;
} PKTMON_COMPONENT_CONTEXT;

typedef struct _PKTMON_EDGE_CONTEXT
{
    LIST_ENTRY ListLink;
    void * EdgeHandle;
    PKTMON_COMPONENT_CONTEXT * CompContext;
    PKTMON_PACKET_TYPE PacketType;
} PKTMON_EDGE_CONTEXT;

typedef void PKTMON_CLIENT_ENUMERATE_COMPONENTS(void);

/*
 * The client talks to the PacketMon NMR provider (PktMon.sys) as measured on
 * Windows 11 26100 (net/spec/PKTMON-NMR-SPEC.md). PktMon is demand-start: it is
 * normally not loaded, and then every call below returns
 * STATUS_DEVICE_NOT_READY without blocking. When the provider attaches, the
 * client re-registers its components through EnumComponents; when it detaches,
 * CleanupComponents drops them locally.
 */

/* {2227E815-8D8B-11D4-ABAD-009027719E09} */
__declspec(selectany) extern const NPIID NPI_PKTMON_ID =
    { 0x2227e815, 0x8d8b, 0x11d4, { 0xab, 0xad, 0x00, 0x90, 0x27, 0x71, 0x9e, 0x09 } };

/* Every block starts with its own size; there is no version field. */
typedef struct _PKTMON_COMPONENT_IN
{
    ULONG Size;                         /* 0x30 */
    PVOID ClientComponentContext;
    PCUNICODE_STRING DriverName;
    PCUNICODE_STRING Name;
    ULONG Type;
    ULONG DirTagIn;
    ULONG DirTagOut;
} PKTMON_COMPONENT_IN;

typedef struct _PKTMON_COMP_PROPERTY_IN
{
    ULONG Size;                         /* 0x18 */
    ULONG PropertyId;
    void const * Value;
    ULONG ValueLength;
} PKTMON_COMP_PROPERTY_IN;

typedef struct _PKTMON_EDGE_IN
{
    ULONG Size;                         /* 0x18 */
    PCUNICODE_STRING Name;
    ULONG DirTagIn;
    ULONG DirTagOut;
} PKTMON_EDGE_IN;

typedef struct _PKTMON_PACKET_LOG_IN
{
    ULONG Size;                         /* 0x28 */
    PNET_BUFFER_LIST Nbl;
    ULONG PacketType;
    ULONG Direction;                    /* inferred, see the spec 6.5 */
    ULONG Reserved;                     /* 2 on Win11; meaning not measured */
    PVOID HeaderInfo;                   /* NULL for NetCx */
} PKTMON_PACKET_LOG_IN;

typedef struct _PKTMON_COMP_ENABLE_IN
{
    ULONG Size;                         /* 0x18 */
    PVOID ClientComponentContext;
    BOOLEAN FlowEnabled;
    BOOLEAN DropEnabled;
} PKTMON_COMP_ENABLE_IN;

typedef NTSTATUS PKTMON_PROVIDER_COMPONENT_REGISTER(PVOID, PKTMON_COMPONENT_IN const *, PVOID *);
typedef void PKTMON_PROVIDER_COMPONENT_UNREGISTER(PVOID, PVOID);
typedef NTSTATUS PKTMON_PROVIDER_SET_COMP_PROPERTY(PVOID, PVOID, PKTMON_COMP_PROPERTY_IN const *);
typedef NTSTATUS PKTMON_PROVIDER_ADD_EDGE(PVOID, PVOID, PKTMON_EDGE_IN const *, PVOID *);
typedef void PKTMON_PROVIDER_NBL_LOG(PVOID, PVOID, PKTMON_PACKET_LOG_IN const *, PVOID);
typedef void PKTMON_PROVIDER_NBL_DROP(PVOID, PVOID, PKTMON_PACKET_LOG_IN const *, PVOID, PVOID);

typedef struct _PKTMON_PROVIDER_DISPATCH
{
    USHORT Version;
    USHORT Size;                        /* 0x38 */
    PKTMON_PROVIDER_COMPONENT_REGISTER * ComponentRegister;
    PKTMON_PROVIDER_COMPONENT_UNREGISTER * ComponentUnregister;
    PKTMON_PROVIDER_SET_COMP_PROPERTY * SetCompProperty;
    PKTMON_PROVIDER_ADD_EDGE * AddEdge;
    PKTMON_PROVIDER_NBL_LOG * NblLog;
    PKTMON_PROVIDER_NBL_DROP * NblDrop;
} PKTMON_PROVIDER_DISPATCH;

typedef void PKTMON_CLIENT_ENABLE(BOOLEAN);
typedef void PKTMON_CLIENT_COMPONENT_ENABLE(PKTMON_COMP_ENABLE_IN const *);
typedef void PKTMON_CLIENT_COMPONENT_CLOSE(PVOID);

typedef struct _PKTMON_CLIENT_DISPATCH
{
    USHORT Version;
    USHORT Size;                        /* 0x20 */
    PKTMON_CLIENT_ENABLE * ClientEnable;
    PKTMON_CLIENT_COMPONENT_ENABLE * ComponentEnable;
    PKTMON_CLIENT_COMPONENT_CLOSE * ComponentClose;
} PKTMON_CLIENT_DISPATCH;

typedef struct _PKTMON_CLIENT
{
    HANDLE NmrHandle;
    PVOID ProviderBinding;
    PKTMON_PROVIDER_DISPATCH const * ProviderDispatch;
    PKTMON_CLIENT_ENUMERATE_COMPONENTS * EnumComponents;
    PKTMON_CLIENT_ENUMERATE_COMPONENTS * CleanupComponents;
    EX_RUNDOWN_REF Rundown;
    NPI_CLIENT_CHARACTERISTICS Characteristics;
    volatile LONG Attached;
    volatile BOOLEAN Enabled;
} PKTMON_CLIENT;

__declspec(selectany) PKTMON_CLIENT PktMonClient;

inline void PktMonClientOnEnable(BOOLEAN Enable)
{
    PktMonClient.Enabled = Enable;
}

inline void PktMonClientOnComponentEnable(PKTMON_COMP_ENABLE_IN const * Enable)
{
    PKTMON_COMPONENT_CONTEXT * Comp;

    if (Enable == NULL || Enable->Size < sizeof(PKTMON_COMP_ENABLE_IN) || Enable->ClientComponentContext == NULL)
        return;
    Comp = static_cast<PKTMON_COMPONENT_CONTEXT *>(Enable->ClientComponentContext);
    Comp->FlowEnabled = Enable->FlowEnabled ? 1 : 0;
    Comp->DropEnabled = Enable->DropEnabled ? 1 : 0;
}

inline void PktMonClientOnComponentClose(PVOID ClientComponentContext)
{
    PKTMON_COMPONENT_CONTEXT * Comp = static_cast<PKTMON_COMPONENT_CONTEXT *>(ClientComponentContext);

    if (Comp != NULL)
    {
        Comp->FlowEnabled = 0;
        Comp->DropEnabled = 0;
    }
}

__declspec(selectany) extern PKTMON_CLIENT_DISPATCH const PktMonClientDispatch =
{
    0, sizeof(PKTMON_CLIENT_DISPATCH),
    PktMonClientOnEnable, PktMonClientOnComponentEnable, PktMonClientOnComponentClose
};

/*
 * Enter only while a provider is attached; leave with PktMonClientRelease.
 *
 * Attached is 0 (none), 1 (attached) or 2 (attaching or detaching), so the
 * test is against 1 and not against zero: state 2 must be refused as firmly
 * as state 0. During the first attach, Attached is 2 while
 * NmrClientAttachProvider runs -- a full call into the provider, not a few
 * instructions -- and ProviderDispatch is still NULL, while the rundown is
 * fresh and would let an acquire through. An adapter starting in that window
 * would be handed a NULL dispatch and dereference it.
 */
FORCEINLINE
PKTMON_PROVIDER_DISPATCH const *
PktMonClientAcquire(void)
{
    if (PktMonClient.Attached != 1 || !ExAcquireRundownProtection(&PktMonClient.Rundown))
        return NULL;
    if (PktMonClient.Attached != 1)
    {
        ExReleaseRundownProtection(&PktMonClient.Rundown);
        return NULL;
    }
    return PktMonClient.ProviderDispatch;
}

FORCEINLINE
void
PktMonClientRelease(void)
{
    ExReleaseRundownProtection(&PktMonClient.Rundown);
}

inline NTSTATUS NTAPI
PktMonClientAttachProvider(
    HANDLE NmrBindingHandle,
    PVOID ClientContext,
    PNPI_REGISTRATION_INSTANCE ProviderRegistrationInstance)
{
    PVOID ProviderBinding = NULL;
    CONST VOID * ProviderDispatch = NULL;
    PKTMON_PROVIDER_DISPATCH const * Dispatch;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(ClientContext);
    UNREFERENCED_PARAMETER(ProviderRegistrationInstance);

    /* One provider at a time. */
    if (InterlockedCompareExchange(&PktMonClient.Attached, 2, 0) != 0)
        return STATUS_NOINTERFACE;

    Status = NmrClientAttachProvider(NmrBindingHandle, &PktMonClient, &PktMonClientDispatch,
                                     &ProviderBinding, &ProviderDispatch);
    Dispatch = static_cast<PKTMON_PROVIDER_DISPATCH const *>(ProviderDispatch);
    if (NT_SUCCESS(Status) && (Dispatch == NULL || Dispatch->Size < sizeof(PKTMON_PROVIDER_DISPATCH)))
        Status = STATUS_NOINTERFACE;
    if (!NT_SUCCESS(Status))
    {
        InterlockedExchange(&PktMonClient.Attached, 0);
        return Status;
    }

    PktMonClient.ProviderBinding = ProviderBinding;
    PktMonClient.ProviderDispatch = Dispatch;
    ExReInitializeRundownProtection(&PktMonClient.Rundown);
    InterlockedExchange(&PktMonClient.Attached, 1);

    if (PktMonClient.EnumComponents != NULL)
        PktMonClient.EnumComponents();
    return STATUS_SUCCESS;
}

inline NTSTATUS NTAPI
PktMonClientDetachProvider(PVOID ClientBindingContext)
{
    UNREFERENCED_PARAMETER(ClientBindingContext);

    /*
     * The wait below blocks, which is legal only below DISPATCH_LEVEL. netio
     * starts a detach at PASSIVE_LEVEL and says so (netio/nmr.c, the comment
     * above the ClientDetachProvider call), so this holds for our provider
     * side; the assert is here to catch a provider that does not.
     */
    NT_ASSERT(KeGetCurrentIrql() < DISPATCH_LEVEL);

    InterlockedExchange(&PktMonClient.Attached, 2);
    ExWaitForRundownProtectionRelease(&PktMonClient.Rundown);
    PktMonClient.Enabled = FALSE;
    PktMonClient.ProviderDispatch = NULL;
    PktMonClient.ProviderBinding = NULL;

    /* The provider's handles are gone with it: drop the components locally. */
    if (PktMonClient.CleanupComponents != NULL)
        PktMonClient.CleanupComponents();

    InterlockedExchange(&PktMonClient.Attached, 0);
    return STATUS_SUCCESS;
}

inline VOID NTAPI
PktMonClientCleanupBindingContext(PVOID ClientBindingContext)
{
    UNREFERENCED_PARAMETER(ClientBindingContext);
}

FORCEINLINE
NTSTATUS
PktMonClientInitializeNoSync(
    _In_ NPI_MODULEID const * ModuleId,
    _In_ PKTMON_CLIENT_ENUMERATE_COMPONENTS * EnumComponents,
    _In_ PKTMON_CLIENT_ENUMERATE_COMPONENTS * CleanupComponents)
{
    NPI_CLIENT_CHARACTERISTICS * Chars = &PktMonClient.Characteristics;
    NTSTATUS Status;

    RtlZeroMemory(&PktMonClient, sizeof(PktMonClient));
    ExInitializeRundownProtection(&PktMonClient.Rundown);
    PktMonClient.EnumComponents = EnumComponents;
    PktMonClient.CleanupComponents = CleanupComponents;

    Chars->Version = 0;
    Chars->Length = sizeof(*Chars);
    Chars->ClientAttachProvider = PktMonClientAttachProvider;
    Chars->ClientDetachProvider = PktMonClientDetachProvider;
    Chars->ClientCleanupBindingContext = PktMonClientCleanupBindingContext;
    Chars->ClientRegistrationInstance.Version = 0;
    Chars->ClientRegistrationInstance.Size = sizeof(NPI_REGISTRATION_INSTANCE);
    Chars->ClientRegistrationInstance.NpiId = &NPI_PKTMON_ID;
    Chars->ClientRegistrationInstance.ModuleId = ModuleId;
    Chars->ClientRegistrationInstance.Number = 0;
    Chars->ClientRegistrationInstance.NpiSpecificCharacteristics = NULL;

    Status = NmrRegisterClient(Chars, &PktMonClient, &PktMonClient.NmrHandle);
    if (!NT_SUCCESS(Status))
        PktMonClient.NmrHandle = NULL;
    return Status;
}

FORCEINLINE
void
PktMonClientUninitialize(void)
{
    if (PktMonClient.NmrHandle == NULL)
        return;
    if (NmrDeregisterClient(PktMonClient.NmrHandle) == STATUS_PENDING)
        NmrWaitForClientDeregisterComplete(PktMonClient.NmrHandle);
    PktMonClient.NmrHandle = NULL;
}

FORCEINLINE
NTSTATUS
PktMonClientComponentRegister(
    _Out_ PKTMON_COMPONENT_CONTEXT * CompContext,
    _In_ UNICODE_STRING const * Name,
    _In_ UNICODE_STRING const * Description,
    _In_ PKTMON_COMPONENT_TYPE Type,
    _In_ NDIS_MEDIUM MediaType,
    _In_ PKTMON_DIRECTION_TAG DirTagIn,
    _In_ PKTMON_DIRECTION_TAG DirTagOut)
{
    PKTMON_PROVIDER_DISPATCH const * Dispatch;
    PKTMON_COMPONENT_IN In;
    NTSTATUS Status;

    RtlZeroMemory(CompContext, sizeof(*CompContext));
    InitializeListHead(&CompContext->ListLink);
    InitializeListHead(&CompContext->EdgeList);
    CompContext->CompType = Type;
    CompContext->PacketType = MediaType == NdisMedium802_3 ? PktMonPayload_Ethernet : PktMonPayload_Unknown;

    Dispatch = PktMonClientAcquire();
    if (Dispatch == NULL)
        return STATUS_DEVICE_NOT_READY;

    RtlZeroMemory(&In, sizeof(In));
    In.Size = sizeof(In);
    In.ClientComponentContext = CompContext;
    In.DriverName = Name;
    In.Name = Description;
    In.Type = Type;
    In.DirTagIn = DirTagIn;
    In.DirTagOut = DirTagOut;
    Status = Dispatch->ComponentRegister(PktMonClient.ProviderBinding, &In, &CompContext->CompHandle);
    if (!NT_SUCCESS(Status))
        CompContext->CompHandle = NULL;
    PktMonClientRelease();
    return Status;
}

FORCEINLINE
void
PktMonClientComponentUnregister(
    _Inout_ PKTMON_COMPONENT_CONTEXT * CompContext)
{
    PKTMON_PROVIDER_DISPATCH const * Dispatch;

    if (CompContext->CompHandle == NULL)
        return;
    Dispatch = PktMonClientAcquire();
    if (Dispatch != NULL)
    {
        Dispatch->ComponentUnregister(PktMonClient.ProviderBinding, CompContext->CompHandle);
        PktMonClientRelease();
    }
    CompContext->CompHandle = NULL;
    CompContext->FlowEnabled = 0;
    CompContext->DropEnabled = 0;
}

FORCEINLINE
NTSTATUS
PktMonClientSetCompProperty(
    _In_ PKTMON_COMPONENT_CONTEXT * CompContext,
    _In_ PKTMON_COMP_PROPERTY_ID PropertyId,
    _In_reads_bytes_(PropertySize) void const * Property,
    _In_ ULONG PropertySize)
{
    PKTMON_PROVIDER_DISPATCH const * Dispatch;
    PKTMON_COMP_PROPERTY_IN In;
    NTSTATUS Status;

    if (CompContext->CompHandle == NULL)
        return STATUS_DEVICE_NOT_READY;
    Dispatch = PktMonClientAcquire();
    if (Dispatch == NULL)
        return STATUS_DEVICE_NOT_READY;

    RtlZeroMemory(&In, sizeof(In));
    In.Size = sizeof(In);
    In.PropertyId = PropertyId;
    In.Value = Property;
    In.ValueLength = PropertySize;
    Status = Dispatch->SetCompProperty(PktMonClient.ProviderBinding, CompContext->CompHandle, &In);
    PktMonClientRelease();
    return Status;
}

FORCEINLINE
NTSTATUS
PktMonClientAddEdge(
    _In_ PKTMON_COMPONENT_CONTEXT * CompContext,
    _In_ UNICODE_STRING * Name,
    _In_ PKTMON_DIRECTION_TAG DirTagIn,
    _In_ PKTMON_DIRECTION_TAG DirTagOut,
    _In_ NDIS_MEDIUM MediaType,
    _Out_ PKTMON_EDGE_CONTEXT * EdgeContext)
{
    PKTMON_PROVIDER_DISPATCH const * Dispatch;
    PKTMON_EDGE_IN In;
    NTSTATUS Status;

    RtlZeroMemory(EdgeContext, sizeof(*EdgeContext));
    InitializeListHead(&EdgeContext->ListLink);
    EdgeContext->CompContext = CompContext;
    EdgeContext->PacketType = MediaType == NdisMedium802_3 ? PktMonPayload_Ethernet : PktMonPayload_Unknown;

    if (CompContext->CompHandle == NULL)
        return STATUS_DEVICE_NOT_READY;
    Dispatch = PktMonClientAcquire();
    if (Dispatch == NULL)
        return STATUS_DEVICE_NOT_READY;

    RtlZeroMemory(&In, sizeof(In));
    In.Size = sizeof(In);
    In.Name = Name;
    In.DirTagIn = DirTagIn;
    In.DirTagOut = DirTagOut;
    Status = Dispatch->AddEdge(PktMonClient.ProviderBinding, CompContext->CompHandle, &In, &EdgeContext->EdgeHandle);
    if (NT_SUCCESS(Status))
    {
        InsertTailList(&CompContext->EdgeList, &EdgeContext->ListLink);
        CompContext->EdgeCount++;
    }
    else
    {
        EdgeContext->EdgeHandle = NULL;
    }
    PktMonClientRelease();
    return Status;
}

/* Free when no capture runs: one flag test, no provider call. */
FORCEINLINE
void
PktMonClientLogNbl(
    _In_ PKTMON_EDGE_CONTEXT const * EdgeContext,
    _In_ PNET_BUFFER_LIST Nbl,
    _In_ ULONG Direction)
{
    PKTMON_PROVIDER_DISPATCH const * Dispatch;
    PKTMON_PACKET_LOG_IN In;

    if (!PktMonClient.Enabled || EdgeContext == NULL || EdgeContext->EdgeHandle == NULL ||
        EdgeContext->CompContext == NULL || !EdgeContext->CompContext->FlowEnabled)
        return;
    Dispatch = PktMonClientAcquire();
    if (Dispatch == NULL)
        return;

    RtlZeroMemory(&In, sizeof(In));
    In.Size = sizeof(In);
    In.Nbl = Nbl;
    In.PacketType = EdgeContext->PacketType;
    In.Direction = Direction;
    In.Reserved = 2;
    Dispatch->NblLog(PktMonClient.ProviderBinding, EdgeContext->EdgeHandle, &In, NULL);
    PktMonClientRelease();
}

/* DROP_REPORT_IN is not measured yet (spec 6.7): drops are not reported. */
#define PKTMON_DROP_NBL(_CompContext, _Nbl, _Direction, _Reason, _Location) \
    { (void)(_CompContext); (void)(_Nbl); (void)(_Direction); (void)(_Reason); (void)(_Location); }

#define PKTMON_LOG_NBL_NDIS(_EdgeContext, _Nbl, _Direction) \
    PktMonClientLogNbl((_EdgeContext), (_Nbl), (ULONG)(_Direction))
