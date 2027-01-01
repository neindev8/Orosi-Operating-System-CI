/*
 * PROJECT:     LiberNT PacketMon provider
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The PacketMon NMR provider NetAdapterCx's client attaches to
 *
 * NetAdapterCx has carried a complete PacketMon client since it was ported: it
 * registers at DriverEntry, re-enumerates its adapters when a provider
 * attaches, and registers a component with three properties and a lower edge
 * for each one. Nothing in the tree offered the NPI it asks for, so every
 * component register returned STATUS_DEVICE_NOT_READY. That status is not a
 * fault - Windows returns it too while PktMon is unloaded, and the adapter
 * must come up regardless - but it means nothing was ever captured. This is
 * the missing half.
 *
 * What is NOT here: a capture session. A component that no one has enabled is
 * told so, and NblLog does nothing for it. That is deliberate rather than
 * unfinished: on Windows the provider only logs once pktmon enables a
 * component, and a provider that logged unconditionally would be writing
 * packets nobody asked for. The enable path is present and honest, so adding
 * a session later does not change this interface.
 *
 * Shapes and behaviour measured on Windows 11 26100: net/spec/PKTMON-NMR-SPEC.md
 */

#include <ntifs.h>
#include <ndis.h>
#include <netioddk.h>

#include "pktmonp.h"

#define PKTMON_TAG 'nMkP'

/* One per component a client registered; lives on its binding's list. */
typedef struct _PKTMON_COMPONENT
{
    LIST_ENTRY Link;
    LIST_ENTRY EdgeList;
    PVOID ClientComponentContext;
    ULONG Type;
    ULONG DirTagIn;
    ULONG DirTagOut;
    ULONG IfIndex;
    ULONG NdisMedium;
    UCHAR PhysAddress[32];
    ULONG PhysAddressLength;
    BOOLEAN FlowEnabled;
    BOOLEAN DropEnabled;
} PKTMON_COMPONENT, *PPKTMON_COMPONENT;

typedef struct _PKTMON_EDGE
{
    LIST_ENTRY Link;
    PPKTMON_COMPONENT Component;
    ULONG DirTagIn;
    ULONG DirTagOut;
} PKTMON_EDGE, *PPKTMON_EDGE;

/* One per attached client, as the measured provider keeps them. */
typedef struct _PKTMON_BINDING
{
    LIST_ENTRY Link;
    HANDLE NmrBindingHandle;
    PVOID ClientContext;
    PKTMON_CLIENT_DISPATCH const * ClientDispatch;
    LIST_ENTRY ComponentList;
} PKTMON_BINDING, *PPKTMON_BINDING;

static HANDLE PktMonProviderHandle;
static LIST_ENTRY PktMonBindings;
static FAST_MUTEX PktMonLock;

/*
 * Whether capture is on at all. pktmon start/stop moves this; until something
 * does, it is FALSE and every client is told so at attach.
 */
static BOOLEAN PktMonCaptureEnabled;

static
PPKTMON_COMPONENT
PktMonFindComponent(
    _In_ PPKTMON_BINDING Binding,
    _In_ PVOID Handle)
{
    PLIST_ENTRY Entry;

    for (Entry = Binding->ComponentList.Flink;
         Entry != &Binding->ComponentList;
         Entry = Entry->Flink)
    {
        PPKTMON_COMPONENT Component = CONTAINING_RECORD(Entry, PKTMON_COMPONENT, Link);

        if (Component == (PPKTMON_COMPONENT)Handle)
            return Component;
    }

    /* A handle this binding does not own is a caller error, not ours. */
    return NULL;
}

static
NTSTATUS
PktMonComponentRegister(
    _In_ PVOID ProviderBindingContext,
    _In_ PKTMON_COMPONENT_IN const *In,
    _Outptr_ PVOID *ComponentHandle)
{
    PPKTMON_BINDING Binding = ProviderBindingContext;
    PPKTMON_COMPONENT Component;

    if (Binding == NULL || In == NULL || ComponentHandle == NULL)
        return STATUS_INVALID_PARAMETER;

    *ComponentHandle = NULL;

    /* Every block carries its own size and there is no version field, so the
       size is the only thing that says the caller speaks this interface. */
    if (In->Size != sizeof(*In))
        return STATUS_INVALID_PARAMETER;

    Component = ExAllocatePoolZero(NonPagedPoolNx, sizeof(*Component), PKTMON_TAG);
    if (Component == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    InitializeListHead(&Component->EdgeList);
    Component->ClientComponentContext = In->ClientComponentContext;
    Component->Type = In->Type;
    Component->DirTagIn = In->DirTagIn;
    Component->DirTagOut = In->DirTagOut;

    ExAcquireFastMutex(&PktMonLock);
    InsertTailList(&Binding->ComponentList, &Component->Link);
    ExReleaseFastMutex(&PktMonLock);

    *ComponentHandle = Component;
    return STATUS_SUCCESS;
}

static
void
PktMonComponentUnregister(
    _In_ PVOID ProviderBindingContext,
    _In_ PVOID ComponentHandle)
{
    PPKTMON_BINDING Binding = ProviderBindingContext;
    PPKTMON_COMPONENT Component;

    if (Binding == NULL || ComponentHandle == NULL)
        return;

    ExAcquireFastMutex(&PktMonLock);

    Component = PktMonFindComponent(Binding, ComponentHandle);
    if (Component != NULL)
        RemoveEntryList(&Component->Link);

    ExReleaseFastMutex(&PktMonLock);

    if (Component == NULL)
        return;

    while (!IsListEmpty(&Component->EdgeList))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Component->EdgeList);

        ExFreePoolWithTag(CONTAINING_RECORD(Entry, PKTMON_EDGE, Link), PKTMON_TAG);
    }

    ExFreePoolWithTag(Component, PKTMON_TAG);
}

static
NTSTATUS
PktMonSetCompProperty(
    _In_ PVOID ProviderBindingContext,
    _In_ PVOID ComponentHandle,
    _In_ PKTMON_COMP_PROPERTY_IN const *In)
{
    PPKTMON_BINDING Binding = ProviderBindingContext;
    PPKTMON_COMPONENT Component;
    NTSTATUS Status = STATUS_SUCCESS;

    if (Binding == NULL || ComponentHandle == NULL || In == NULL)
        return STATUS_INVALID_PARAMETER;

    if (In->Size != sizeof(*In) || In->Value == NULL)
        return STATUS_INVALID_PARAMETER;

    ExAcquireFastMutex(&PktMonLock);

    Component = PktMonFindComponent(Binding, ComponentHandle);
    if (Component == NULL)
    {
        ExReleaseFastMutex(&PktMonLock);
        return STATUS_INVALID_PARAMETER;
    }

    switch (In->PropertyId)
    {
        case PktMonCompProp_IfIndex:
            if (In->ValueLength != sizeof(ULONG))
                Status = STATUS_INVALID_PARAMETER;
            else
                Component->IfIndex = *(ULONG UNALIGNED const *)In->Value;
            break;

        case PktMonCompProp_NdisMedium:
            if (In->ValueLength != sizeof(ULONG))
                Status = STATUS_INVALID_PARAMETER;
            else
                Component->NdisMedium = *(ULONG UNALIGNED const *)In->Value;
            break;

        case PktMonCompProp_PhysAddress:
            /* The client sends the length its adapter reported; anything
               longer than the field would be a buffer overrun, so it is
               refused rather than clamped - a truncated address recorded as
               if it were whole is worse than no address. */
            if (In->ValueLength > sizeof(Component->PhysAddress))
                Status = STATUS_INVALID_PARAMETER;
            else
            {
                RtlCopyMemory(Component->PhysAddress, In->Value, In->ValueLength);
                Component->PhysAddressLength = In->ValueLength;
            }
            break;

        default:
            /* A property this provider does not keep. Saying so is better
               than accepting it and dropping it. */
            Status = STATUS_NOT_SUPPORTED;
            break;
    }

    ExReleaseFastMutex(&PktMonLock);
    return Status;
}

static
NTSTATUS
PktMonAddEdge(
    _In_ PVOID ProviderBindingContext,
    _In_ PVOID ComponentHandle,
    _In_ PKTMON_EDGE_IN const *In,
    _Outptr_ PVOID *EdgeHandle)
{
    PPKTMON_BINDING Binding = ProviderBindingContext;
    PPKTMON_COMPONENT Component;
    PPKTMON_EDGE Edge;

    if (Binding == NULL || ComponentHandle == NULL || In == NULL || EdgeHandle == NULL)
        return STATUS_INVALID_PARAMETER;

    *EdgeHandle = NULL;

    if (In->Size != sizeof(*In))
        return STATUS_INVALID_PARAMETER;

    Edge = ExAllocatePoolZero(NonPagedPoolNx, sizeof(*Edge), PKTMON_TAG);
    if (Edge == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    ExAcquireFastMutex(&PktMonLock);

    Component = PktMonFindComponent(Binding, ComponentHandle);
    if (Component == NULL)
    {
        ExReleaseFastMutex(&PktMonLock);
        ExFreePoolWithTag(Edge, PKTMON_TAG);
        return STATUS_INVALID_PARAMETER;
    }

    Edge->Component = Component;
    Edge->DirTagIn = In->DirTagIn;
    Edge->DirTagOut = In->DirTagOut;
    InsertTailList(&Component->EdgeList, &Edge->Link);

    ExReleaseFastMutex(&PktMonLock);

    *EdgeHandle = Edge;
    return STATUS_SUCCESS;
}

static
void
PktMonNblLog(
    _In_ PVOID ProviderBindingContext,
    _In_ PVOID ComponentHandle,
    _In_ PKTMON_PACKET_LOG_IN const *In,
    _In_opt_ PVOID EdgeHandle)
{
    UNREFERENCED_PARAMETER(ComponentHandle);
    UNREFERENCED_PARAMETER(EdgeHandle);

    if (ProviderBindingContext == NULL || In == NULL || In->Size != sizeof(*In))
        return;

    /* No capture session exists yet, so there is nowhere to put this packet.
       The call is accepted and dropped on purpose: the client logs on its
       datapath and must not be given an error it would have to handle per
       packet. When a session is added it is read here. */
}

static
void
PktMonNblDrop(
    _In_ PVOID ProviderBindingContext,
    _In_ PVOID ComponentHandle,
    _In_ PKTMON_PACKET_LOG_IN const *In,
    _In_opt_ PVOID EdgeHandle,
    _In_opt_ PVOID DropReason)
{
    UNREFERENCED_PARAMETER(ComponentHandle);
    UNREFERENCED_PARAMETER(EdgeHandle);
    UNREFERENCED_PARAMETER(DropReason);

    if (ProviderBindingContext == NULL || In == NULL || In->Size != sizeof(*In))
        return;
}

static const PKTMON_PROVIDER_DISPATCH PktMonProviderDispatch =
{
    0,
    sizeof(PKTMON_PROVIDER_DISPATCH),
    PktMonComponentRegister,
    PktMonComponentUnregister,
    PktMonSetCompProperty,
    PktMonAddEdge,
    PktMonNblLog,
    PktMonNblDrop,
};

static
NTSTATUS
PktMonProviderAttachClient(
    _In_ HANDLE NmrBindingHandle,
    _In_ PVOID ProviderContext,
    _In_ PNPI_REGISTRATION_INSTANCE ClientRegistrationInstance,
    _In_ PVOID ClientBindingContext,
    _In_ CONST VOID *ClientDispatch,
    _Outptr_ PVOID *ProviderBindingContext,
    _Outptr_ CONST VOID **ProviderDispatch)
{
    PPKTMON_BINDING Binding;
    PKTMON_CLIENT_DISPATCH const *Dispatch = ClientDispatch;

    UNREFERENCED_PARAMETER(ProviderContext);
    UNREFERENCED_PARAMETER(ClientRegistrationInstance);

    *ProviderBindingContext = NULL;
    *ProviderDispatch = NULL;

    /* A client whose dispatch is smaller than this interface cannot be called
       through safely, so it is refused rather than truncated. */
    if (Dispatch == NULL || Dispatch->Size < sizeof(*Dispatch))
        return STATUS_INVALID_PARAMETER;

    Binding = ExAllocatePoolZero(NonPagedPoolNx, sizeof(*Binding), PKTMON_TAG);
    if (Binding == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    InitializeListHead(&Binding->ComponentList);
    Binding->NmrBindingHandle = NmrBindingHandle;
    Binding->ClientContext = ClientBindingContext;
    Binding->ClientDispatch = Dispatch;

    /* A provider completes an attach by filling in its binding context and
       dispatch and returning: netio's nmr.c reads both out-parameters from
       this callback (nmr.c:557 and :579) and there is no provider-side
       completion call to make. */
    ExAcquireFastMutex(&PktMonLock);
    InsertTailList(&PktMonBindings, &Binding->Link);
    ExReleaseFastMutex(&PktMonLock);

    *ProviderBindingContext = Binding;
    *ProviderDispatch = &PktMonProviderDispatch;

    /*
     * The measured provider pushes its current configuration to a new client
     * inside the attach, before it returns, so the client knows whether
     * capture is on before it registers anything. Doing it afterwards would
     * leave a window in which the client has components the provider has not
     * told about the current state.
     */
    if (Dispatch->ClientEnable != NULL)
        Dispatch->ClientEnable(PktMonCaptureEnabled);

    return STATUS_SUCCESS;
}

static
NTSTATUS
PktMonProviderDetachClient(
    _In_ PVOID ProviderBindingContext)
{
    PPKTMON_BINDING Binding = ProviderBindingContext;

    if (Binding == NULL)
        return STATUS_SUCCESS;

    /* Unlink only. The components, the edges and the binding itself are freed in
       CleanupBindingContext, because NMR calls that with THIS SAME POINTER after
       both sides have marked detached: NmrStartDetach calls this callback, and
       NmrFinishBinding then calls ProviderCleanupBindingContext with
       Binding->ProviderBindingContext. Freeing here hands NMR a pointer it still
       passes back, which is latent only while that callback stays empty. */
    ExAcquireFastMutex(&PktMonLock);
    RemoveEntryList(&Binding->Link);
    ExReleaseFastMutex(&PktMonLock);

    return STATUS_SUCCESS;
}

static
void
PktMonProviderCleanupBindingContext(
    _In_ PVOID ProviderBindingContext)
{
    PPKTMON_BINDING Binding = ProviderBindingContext;
    LIST_ENTRY Dead;

    if (Binding == NULL)
        return;

    /* The client drops its own components on detach, so anything still on this
       list is ours to free.

       The list is moved out under PktMonLock because PktMonComponentRegister
       inserts into this same ComponentList while holding it. Draining it with
       the lock released let a RemoveHeadList here run against an InsertTailList
       there, which corrupts both. Unlinking the binding from PktMonBindings does
       not make that safe by itself: a caller already holds this binding as its
       ProviderBindingContext and never looks at the list again.

       What makes the frees below safe outside the lock is NMR's ordering, not
       the lock: this callback runs only once BOTH sides are detached, so no
       client call can still be on its way in. The splice keeps the list
       invariant honest for the window before that; the frees then run at
       PASSIVE_LEVEL rather than under a mutex. */
    InitializeListHead(&Dead);

    ExAcquireFastMutex(&PktMonLock);
    while (!IsListEmpty(&Binding->ComponentList))
    {
        InsertTailList(&Dead, RemoveHeadList(&Binding->ComponentList));
    }
    ExReleaseFastMutex(&PktMonLock);

    while (!IsListEmpty(&Dead))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Dead);
        PPKTMON_COMPONENT Component = CONTAINING_RECORD(Entry, PKTMON_COMPONENT, Link);

        while (!IsListEmpty(&Component->EdgeList))
        {
            PLIST_ENTRY EdgeEntry = RemoveHeadList(&Component->EdgeList);

            ExFreePoolWithTag(CONTAINING_RECORD(EdgeEntry, PKTMON_EDGE, Link), PKTMON_TAG);
        }

        ExFreePoolWithTag(Component, PKTMON_TAG);
    }

    ExFreePoolWithTag(Binding, PKTMON_TAG);
}

/* {6C5E7E41-3B0C-4C5E-9E2A-5B1E7A0D4F21} - this provider's module id. */
static const NPI_MODULEID PktMonModuleId =
{
    sizeof(NPI_MODULEID),
    MIT_GUID,
    /* NPI_MODULEID holds the id in an anonymous union (netiodef.h:1206), so the
       GUID needs its own brace level. */
    { { 0x6c5e7e41, 0x3b0c, 0x4c5e, { 0x9e, 0x2a, 0x5b, 0x1e, 0x7a, 0x0d, 0x4f, 0x21 } } }
};

static const NPI_PROVIDER_CHARACTERISTICS PktMonProviderCharacteristics =
{
    0,
    sizeof(NPI_PROVIDER_CHARACTERISTICS),
    PktMonProviderAttachClient,
    PktMonProviderDetachClient,
    PktMonProviderCleanupBindingContext,
    {
        0,
        sizeof(NPI_REGISTRATION_INSTANCE),
        &PktMonNpiId,
        &PktMonModuleId,
        0,
        NULL                /* NpiSpecificCharacteristics: NULL, as measured */
    }
};

static
VOID
NTAPI
PktMonUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);

    if (PktMonProviderHandle != NULL)
    {
        if (NmrDeregisterProvider(PktMonProviderHandle) == STATUS_PENDING)
            NmrWaitForProviderDeregisterComplete(PktMonProviderHandle);

        PktMonProviderHandle = NULL;
    }
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);

    InitializeListHead(&PktMonBindings);
    ExInitializeFastMutex(&PktMonLock);
    PktMonCaptureEnabled = FALSE;

    DriverObject->DriverUnload = PktMonUnload;

    Status = NmrRegisterProvider(&PktMonProviderCharacteristics,
                                 NULL,
                                 &PktMonProviderHandle);
    if (!NT_SUCCESS(Status))
    {
        /* Without the NPI there is nothing this driver can do, and a client
           that cannot attach gets STATUS_DEVICE_NOT_READY, which is what it
           got before this driver existed. Failing the load says so plainly
           rather than sitting there registered for nothing. */
        PktMonProviderHandle = NULL;
        return Status;
    }

    return STATUS_SUCCESS;
}
