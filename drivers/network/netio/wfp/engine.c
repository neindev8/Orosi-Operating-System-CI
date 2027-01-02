/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform filter engine: sessions, objects and classification
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "wfp.h"
#include <drivers/wfp/wfpioctl.h>

#ifndef WFP_PEND_NO_RUST
#define NDEBUG
#include <reactos/debug.h>

/* wfp/pend-rs (sd.rs): RtlValidRelativeSecurityDescriptor(Buffer, Length, 0) in Rust */
UCHAR __cdecl wfp_sd_valid_relative(const UCHAR *Buffer, ULONG Length);
#endif

/* M3 stage 0 classify telemetry, produced in both modes for the Off/On A/B. */
LONG64 g_WfpClassifyAtDispatch = 0;
LONG64 g_WfpClassifyAtPassive = 0;
LONG g_WfpMatchHighWater = 0;

#define WFP_MATCH_STACK 64   /* per-classify match window: 64 filter POINTERS =
                              * 512B x64 / 256B i386. Overflow is an OBSERVABLE error
                              * (fail-closed at ALE auth layers in On), never a silent
                              * drop (the old 16 was a silent correctness bug). */

typedef struct _WFP_MATCH
{
    PWFP_FILTER Filter;
    PWFP_FLOW_CONTEXT FlowContext;
    UINT64 Context;
    BOOLEAN Call;
} WFP_MATCH, *PWFP_MATCH;

static const GUID WfpUniversalSubLayerKey =
    { 0xeebecc03, 0xced4, 0x4380, { 0x81, 0x9a, 0x27, 0x34, 0x39, 0x7b, 0x2b, 0x74 } };

KSPIN_LOCK WfpLock;
LIST_ENTRY WfpCallouts = { &WfpCallouts, &WfpCallouts };
LONG WfpLayerFilters[WFP_MAX_LAYERS];
NDIS_HANDLE WfpNblPool;

static LIST_ENTRY WfpSessions = { &WfpSessions, &WfpSessions };
static UINT64 WfpLastSessionId;
#ifdef WFP_TEST_HOOKS
static LONG WfpTestCancelAfterCallout;

/* Test images: see IOCTL_WFP_TEST_CANCEL_AFTER_CALLOUT */
VOID
WfpTestArmCancelAfterCallout(
    _In_ BOOLEAN Armed)
{
    InterlockedExchange(&WfpTestCancelAfterCallout, Armed ? 1 : 0);
}
#endif
static LIST_ENTRY WfpProviders = { &WfpProviders, &WfpProviders };
static LIST_ENTRY WfpSubLayers = { &WfpSubLayers, &WfpSubLayers };
static LIST_ENTRY WfpFilters = { &WfpFilters, &WfpFilters };
static LIST_ENTRY WfpProviderContexts = { &WfpProviderContexts, &WfpProviderContexts };
/* Under WfpLock: classifications collecting in more than one round, and commits waiting for none */
static LONG WfpCollectPins, WfpCommitsWaiting;
static WFP_SUBLAYER WfpUniversalSubLayer;
static KSEMAPHORE WfpTransactionLock;
static LONG WfpInitState;
static UINT32 WfpNextCalloutId;
static UINT64 WfpNextFilterId;
static UINT64 WfpNextProviderContextId;
static UINT64 WfpFilterSequence;

static
VOID
WfpDelay(VOID)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -10 * 1000;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

VOID
WfpInitialize(VOID)
{
    NET_BUFFER_LIST_POOL_PARAMETERS Parameters;
    KIRQL OldIrql;

    if (InterlockedCompareExchange(&WfpInitState, 1, 0) != 0)
    {
        while (WfpInitState != 2)
        {
            WfpDelay();
        }
        return;
    }

    KeInitializeSemaphore(&WfpTransactionLock, 1, 1);

    RtlZeroMemory(&Parameters, sizeof(Parameters));
    Parameters.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Parameters.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Parameters.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Parameters.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    Parameters.fAllocateNetBuffer = TRUE;
    Parameters.PoolTag = WFP_TAG;
    WfpNblPool = NdisAllocateNetBufferListPool(NULL, &Parameters);
    if (!NT_SUCCESS(WfpPendInitialize()))
    {
        DbgPrint("WFP: pended classifications are not available; callouts cannot pend\n");
    }

    WfpUniversalSubLayer.Key = WfpUniversalSubLayerKey;
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    InsertTailList(&WfpSubLayers, &WfpUniversalSubLayer.Link);
    KeReleaseSpinLock(&WfpLock, OldIrql);

    InterlockedExchange(&WfpInitState, 2);
}

static
BOOLEAN
WfpFindLayer(
    _In_ const GUID *Key,
    _Out_ PUINT16 LayerId)
{
    static const GUID Zero;
    ULONG Index;

    if (IsEqualGUID(Key, &Zero))
    {
        return FALSE;
    }

    for (Index = 0; Index < WfpLayerCount; Index++)
    {
        if (IsEqualGUID(Key, &WfpLayers[Index].Key))
        {
            *LayerId = (UINT16)Index;
            return TRUE;
        }
    }
    return FALSE;
}

static
BOOLEAN
WfpFindField(
    _In_ UINT16 LayerId,
    _In_ const GUID *Key,
    _Out_ PUINT16 FieldId)
{
    static const GUID Zero;
    const WFP_LAYER *Layer = &WfpLayers[LayerId];
    ULONG Index;

    if (IsEqualGUID(Key, &Zero))
    {
        return FALSE;
    }

    for (Index = 0; Index < Layer->FieldCount; Index++)
    {
        if (IsEqualGUID(Key, &Layer->Fields[Index]))
        {
            *FieldId = (UINT16)Index;
            return TRUE;
        }
    }
    return FALSE;
}

static
PWFP_SESSION
WfpFindSessionLocked(
    _In_ HANDLE Handle)
{
    PWFP_SESSION Session;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    /* An engine handle is the session id, not its address: a handle kept after its session
       closed cannot name a later session that happens to reuse the memory */
    for (Entry = WfpSessions.Flink; Entry != &WfpSessions; Entry = Entry->Flink)
    {
        Session = CONTAINING_RECORD(Entry, WFP_SESSION, Link);
        if ((ULONG_PTR)Session->Id == (ULONG_PTR)Handle)
        {
            return Session;
        }
    }
    return NULL;
}

static
PWFP_SESSION
WfpFindSession(
    _In_ HANDLE Handle)
{
    PWFP_SESSION Session;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Session = WfpFindSessionLocked(Handle);
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return Session;
}

BOOLEAN
WfpSessionInTransaction(
    _In_ HANDLE Handle)
{
    PWFP_SESSION Session;
    BOOLEAN InTransaction = FALSE;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Session = WfpFindSessionLocked(Handle);
    if (Session != NULL)
    {
        InTransaction = Session->InTransaction;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return InTransaction;
}

static
PWFP_PROVIDER
WfpFindProviderLocked(
    _In_ const GUID *Key)
{
    PWFP_PROVIDER Provider;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpProviders.Flink; Entry != &WfpProviders; Entry = Entry->Flink)
    {
        Provider = CONTAINING_RECORD(Entry, WFP_PROVIDER, Link);
        if (IsEqualGUID(&Provider->Key, Key) && !(Provider->State & WFP_STATE_DELETE_PENDING))
        {
            return Provider;
        }
    }
    return NULL;
}

static
PWFP_PROVIDER_CONTEXT
WfpFindProviderContextLocked(
    _In_ const GUID *Key)
{
    PWFP_PROVIDER_CONTEXT Context;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpProviderContexts.Flink; Entry != &WfpProviderContexts; Entry = Entry->Flink)
    {
        Context = CONTAINING_RECORD(Entry, WFP_PROVIDER_CONTEXT, Link);
        if (IsEqualGUID(&Context->Key, Key) && !(Context->State & WFP_STATE_DELETE_PENDING))
        {
            return Context;
        }
    }
    return NULL;
}

static
PWFP_PROVIDER_CONTEXT
WfpFindProviderContextByIdLocked(
    _In_ UINT64 Id)
{
    PWFP_PROVIDER_CONTEXT Context;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    /* A context waiting to be deleted is already gone as far as a reader is concerned, so a
     * second delete of the same id fails instead of reporting success twice. */
    for (Entry = WfpProviderContexts.Flink; Entry != &WfpProviderContexts; Entry = Entry->Flink)
    {
        Context = CONTAINING_RECORD(Entry, WFP_PROVIDER_CONTEXT, Link);
        if ((Context->Id == Id) && !(Context->State & WFP_STATE_DELETE_PENDING))
        {
            return Context;
        }
    }
    return NULL;
}

static
PWFP_SUBLAYER
WfpFindSubLayerLocked(
    _In_ const GUID *Key)
{
    PWFP_SUBLAYER SubLayer;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpSubLayers.Flink; Entry != &WfpSubLayers; Entry = Entry->Flink)
    {
        SubLayer = CONTAINING_RECORD(Entry, WFP_SUBLAYER, Link);
        if (IsEqualGUID(&SubLayer->Key, Key) && !(SubLayer->State & WFP_STATE_DELETE_PENDING))
        {
            return SubLayer;
        }
    }
    return NULL;
}

static
PWFP_CALLOUT
WfpFindCalloutByKeyLocked(
    _In_ const GUID *Key)
{
    PWFP_CALLOUT Callout;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpCallouts.Flink; Entry != &WfpCallouts; Entry = Entry->Flink)
    {
        Callout = CONTAINING_RECORD(Entry, WFP_CALLOUT, Link);
        if (IsEqualGUID(&Callout->Key, Key))
        {
            return Callout;
        }
    }
    return NULL;
}

PWFP_CALLOUT
WfpFindCalloutById(
    _In_ UINT32 Id)
{
    PWFP_CALLOUT Callout;
    PLIST_ENTRY Entry;

    for (Entry = WfpCallouts.Flink; Entry != &WfpCallouts; Entry = Entry->Flink)
    {
        Callout = CONTAINING_RECORD(Entry, WFP_CALLOUT, Link);
        if (Callout->Id == Id)
        {
            return Callout;
        }
    }
    return NULL;
}

static
BOOLEAN
WfpReleaseCalloutLocked(
    _In_ PWFP_CALLOUT Callout)
{
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    if (--Callout->References != 0)
    {
        return FALSE;
    }
    RemoveEntryList(&Callout->Link);
    return TRUE;
}

VOID
WfpDereferenceCallout(
    _In_ PWFP_CALLOUT Callout)
{
    BOOLEAN Free;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Free = WfpReleaseCalloutLocked(Callout);
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (Free)
    {
        ExFreePoolWithTag(Callout, WFP_TAG);
    }
}

static
VOID
WfpDereferenceFilter(
    _In_ PWFP_FILTER Filter)
{
    if (InterlockedDecrement(&Filter->References) != 0)
    {
        return;
    }

    if (Filter->Callout != NULL)
    {
        WfpDereferenceCallout(Filter->Callout);
    }
    ExFreePoolWithTag(Filter, WFP_TAG);
}

static
VOID
WfpNotifyFilter(
    _In_ PWFP_FILTER Filter,
    _In_ FWPS_CALLOUT_NOTIFY_TYPE Type,
    _In_opt_ const GUID *Key)
{
    PWFP_CALLOUT Callout = Filter->Callout;
    FWPS_CALLOUT_NOTIFY_FN0 NotifyFn = NULL;
    KIRQL OldIrql;

    if (Callout == NULL)
    {
        return;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (Callout->Registered && Callout->NotifyFn != NULL)
    {
        NotifyFn = Callout->NotifyFn;
        InterlockedIncrement(&Callout->Active);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (NotifyFn == NULL)
    {
        return;
    }

    if (Type == FWPS_CALLOUT_NOTIFY_ADD_FILTER)
    {
        Filter->NotifyStatus = NotifyFn(Type, Key, &Filter->Runtime);
        Filter->Notified = NT_SUCCESS(Filter->NotifyStatus);
    }
    else if (Filter->Notified)
    {
        NotifyFn(Type, Key, &Filter->Runtime);
        Filter->Notified = FALSE;
    }
    InterlockedDecrement(&Callout->Active);
}

static
VOID
WfpWaitForCallout(
    _In_ PWFP_CALLOUT Callout)
{
    while (Callout->Active != 0)
    {
        WfpDelay();
    }
}

/* WfpLock, once no classification holds a collection pin; new ones wait meanwhile. The pins
   held last only their access checks: this waits a few clock ticks. PASSIVE_LEVEL. */
static
VOID
WfpAcquireLockUnpinned(
    _Out_ PKIRQL OldIrql)
{
    BOOLEAN Waiting = FALSE;

    for (;;)
    {
        KeAcquireSpinLock(&WfpLock, OldIrql);
        if (WfpCollectPins == 0)
        {
            if (Waiting)
            {
                WfpCommitsWaiting--;
            }
            return;
        }
        if (!Waiting)
        {
            Waiting = TRUE;
            WfpCommitsWaiting++;
        }
        KeReleaseSpinLock(&WfpLock, *OldIrql);
        WfpDelay();
    }
}

static
NTSTATUS
WfpCommit(VOID)
{
    PWFP_FILTER Filter, Added = NULL, Deleted = NULL, Next;
    PWFP_FILTER *Link, *DeletedTail = &Deleted;
    PWFP_PROVIDER Provider;
    PWFP_PROVIDER_CONTEXT Context;
    PWFP_SUBLAYER SubLayer;
    PWFP_CALLOUT Callout;
    LIST_ENTRY FreeList;
    PLIST_ENTRY Entry, NextEntry;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    InitializeListHead(&FreeList);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
    {
        Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
        if ((Filter->State & (WFP_STATE_UNCOMMITTED | WFP_STATE_DELETE_PENDING)) == WFP_STATE_UNCOMMITTED)
        {
            InterlockedIncrement(&Filter->References);
            for (Link = &Added; *Link != NULL; Link = &(*Link)->Next)
            {
                if ((*Link)->Runtime.filterId > Filter->Runtime.filterId)
                {
                    break;
                }
            }
            Filter->Next = *Link;
            *Link = Filter;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    for (Filter = Added; Filter != NULL; Filter = Filter->Next)
    {
        Filter->NotifyStatus = STATUS_SUCCESS;
        WfpNotifyFilter(Filter, FWPS_CALLOUT_NOTIFY_ADD_FILTER, &Filter->Key);
        if (!NT_SUCCESS(Filter->NotifyStatus))
        {
            Status = STATUS_FWP_CALLOUT_NOTIFICATION_FAILED;
        }
    }

    KeEnterCriticalRegion();   /* new classifications wait while this one does */
    WfpAcquireLockUnpinned(&OldIrql);
    for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
        if ((Filter->State & WFP_STATE_UNCOMMITTED) && !NT_SUCCESS(Filter->NotifyStatus))
        {
            Filter->State |= WFP_STATE_DELETE_PENDING;
        }

        if (Filter->State & WFP_STATE_DELETE_PENDING)
        {
            RemoveEntryList(&Filter->Link);
            InitializeListHead(&Filter->Link);   /* unlinked: a resuming classify checks this */
            if (!(Filter->State & WFP_STATE_UNCOMMITTED))
            {
                InterlockedDecrement(&WfpLayerFilters[Filter->LayerId]);
            }
            Filter->Next = NULL;
            *DeletedTail = Filter;
            DeletedTail = &Filter->Next;
        }
        else if (Filter->State & WFP_STATE_UNCOMMITTED)
        {
            Filter->State = 0;
            InterlockedIncrement(&WfpLayerFilters[Filter->LayerId]);
        }
    }

    for (Entry = WfpCallouts.Flink; Entry != &WfpCallouts; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Callout = CONTAINING_RECORD(Entry, WFP_CALLOUT, Link);
        if (Callout->State & WFP_STATE_DELETE_PENDING)
        {
            Callout->State = 0;
            Callout->Added = FALSE;
            Callout->OwnerSession = 0;
            if (Callout->Mgmt != NULL)
            {
                InsertTailList(&FreeList, &Callout->Mgmt->Link);
                Callout->Mgmt = NULL;
            }
            if (WfpReleaseCalloutLocked(Callout))
            {
                InsertTailList(&FreeList, &Callout->Link);
            }
        }
        else
        {
            Callout->State = 0;
        }
    }

    for (Entry = WfpSubLayers.Flink; Entry != &WfpSubLayers; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        SubLayer = CONTAINING_RECORD(Entry, WFP_SUBLAYER, Link);
        if (SubLayer->State & WFP_STATE_DELETE_PENDING)
        {
            RemoveEntryList(&SubLayer->Link);
            InsertTailList(&FreeList, &SubLayer->Link);
        }
        SubLayer->State = 0;
    }

    for (Entry = WfpProviders.Flink; Entry != &WfpProviders; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Provider = CONTAINING_RECORD(Entry, WFP_PROVIDER, Link);
        if (Provider->State & WFP_STATE_DELETE_PENDING)
        {
            RemoveEntryList(&Provider->Link);
            InsertTailList(&FreeList, &Provider->Link);
        }
        Provider->State = 0;
    }

    for (Entry = WfpProviderContexts.Flink; Entry != &WfpProviderContexts; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Context = CONTAINING_RECORD(Entry, WFP_PROVIDER_CONTEXT, Link);
        if (Context->State & WFP_STATE_DELETE_PENDING)
        {
            RemoveEntryList(&Context->Link);
            InsertTailList(&FreeList, &Context->Link);
        }
        Context->State = 0;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    KeLeaveCriticalRegion();

    for (Filter = Added; Filter != NULL; Filter = Next)
    {
        Next = Filter->Next;
        WfpDereferenceFilter(Filter);
    }

    for (Filter = Deleted; Filter != NULL; Filter = Next)
    {
        Next = Filter->Next;
        if (Filter->Callout != NULL)
        {
            WfpWaitForCallout(Filter->Callout);
        }
        WfpNotifyFilter(Filter, FWPS_CALLOUT_NOTIFY_DELETE_FILTER, NULL);
        WfpDereferenceFilter(Filter);
    }

    while (!IsListEmpty(&FreeList))
    {
        ExFreePoolWithTag(RemoveHeadList(&FreeList), WFP_TAG);
    }
    return Status;
}

static
VOID
WfpAbort(VOID)
{
    PWFP_FILTER Filter, Removed = NULL, Next;
    PWFP_PROVIDER Provider;
    PWFP_PROVIDER_CONTEXT Context;
    PWFP_SUBLAYER SubLayer;
    PWFP_CALLOUT Callout;
    LIST_ENTRY FreeList;
    PLIST_ENTRY Entry, NextEntry;
    KIRQL OldIrql;

    InitializeListHead(&FreeList);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
        if (Filter->State & WFP_STATE_UNCOMMITTED)
        {
            RemoveEntryList(&Filter->Link);
            InitializeListHead(&Filter->Link);
            Filter->Next = Removed;
            Removed = Filter;
        }
        else
        {
            Filter->State = 0;
        }
    }

    for (Entry = WfpCallouts.Flink; Entry != &WfpCallouts; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Callout = CONTAINING_RECORD(Entry, WFP_CALLOUT, Link);
        if (Callout->State & WFP_STATE_UNCOMMITTED)
        {
            Callout->State = 0;
            Callout->Added = FALSE;
            Callout->OwnerSession = 0;
            if (Callout->Mgmt != NULL)
            {
                InsertTailList(&FreeList, &Callout->Mgmt->Link);
                Callout->Mgmt = NULL;
            }
            if (WfpReleaseCalloutLocked(Callout))
            {
                InsertTailList(&FreeList, &Callout->Link);
            }
        }
        else
        {
            Callout->State = 0;
        }
    }

    for (Entry = WfpSubLayers.Flink; Entry != &WfpSubLayers; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        SubLayer = CONTAINING_RECORD(Entry, WFP_SUBLAYER, Link);
        if (SubLayer->State & WFP_STATE_UNCOMMITTED)
        {
            RemoveEntryList(&SubLayer->Link);
            InsertTailList(&FreeList, &SubLayer->Link);
        }
        SubLayer->State = 0;
    }

    for (Entry = WfpProviders.Flink; Entry != &WfpProviders; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Provider = CONTAINING_RECORD(Entry, WFP_PROVIDER, Link);
        if (Provider->State & WFP_STATE_UNCOMMITTED)
        {
            RemoveEntryList(&Provider->Link);
            InsertTailList(&FreeList, &Provider->Link);
        }
        Provider->State = 0;
    }

    for (Entry = WfpProviderContexts.Flink; Entry != &WfpProviderContexts; Entry = NextEntry)
    {
        NextEntry = Entry->Flink;
        Context = CONTAINING_RECORD(Entry, WFP_PROVIDER_CONTEXT, Link);
        if (Context->State & WFP_STATE_UNCOMMITTED)
        {
            RemoveEntryList(&Context->Link);
            InsertTailList(&FreeList, &Context->Link);
        }
        Context->State = 0;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    for (Filter = Removed; Filter != NULL; Filter = Next)
    {
        Next = Filter->Next;
        WfpDereferenceFilter(Filter);
    }

    while (!IsListEmpty(&FreeList))
    {
        ExFreePoolWithTag(RemoveHeadList(&FreeList), WFP_TAG);
    }
}

static
NTSTATUS
WfpAcquireTransaction(
    _In_ PWFP_SESSION Session)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    Timeout.QuadPart = -10000LL * Session->TransactionTimeout;
    Status = KeWaitForSingleObject(&WfpTransactionLock,
                                   Executive,
                                   KernelMode,
                                   FALSE,
                                   Session->TransactionTimeout != 0 ? &Timeout : NULL);
    return Status == STATUS_SUCCESS ? STATUS_SUCCESS : STATUS_FWP_TIMEOUT;
}

static
NTSTATUS
WfpBeginOperation(
    _In_ HANDLE EngineHandle,
    _Out_ PWFP_SESSION *Session,
    _Out_ PBOOLEAN Implicit)
{
    NTSTATUS Status;

    WfpInitialize();

    *Implicit = FALSE;
    *Session = WfpFindSession(EngineHandle);
    if (*Session == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }

    if ((*Session)->InTransaction)
    {
        return STATUS_SUCCESS;
    }

    Status = WfpAcquireTransaction(*Session);
    if (NT_SUCCESS(Status))
    {
        *Implicit = TRUE;
    }
    return Status;
}

static
NTSTATUS
WfpEndOperation(
    _In_ BOOLEAN Implicit,
    _In_ NTSTATUS Status)
{
    if (!Implicit)
    {
        return Status;
    }

    if (NT_SUCCESS(Status))
    {
        Status = WfpCommit();
    }
    else
    {
        WfpAbort();
    }
    KeReleaseSemaphore(&WfpTransactionLock, IO_NO_INCREMENT, 1, FALSE);
    return Status;
}

static
BOOLEAN
WfpSubLayerInUseLocked(
    _In_ PWFP_SUBLAYER SubLayer)
{
    PWFP_FILTER Filter;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
    {
        Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
        if (Filter->SubLayer == SubLayer && !(Filter->State & WFP_STATE_DELETE_PENDING))
        {
            return TRUE;
        }
    }
    return FALSE;
}

NTSTATUS
NTAPI
FwpmEngineOpen0(
    _In_opt_ const wchar_t *serverName,
    _In_ UINT32 authnService,
    _In_opt_ SEC_WINNT_AUTH_IDENTITY_W *authIdentity,
    _In_opt_ const FWPM_SESSION0 *session,
    _Out_ HANDLE *engineHandle)
{
    PWFP_SESSION Session;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(authnService);
    UNREFERENCED_PARAMETER(authIdentity);

    if (engineHandle == NULL || serverName != NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    WfpInitialize();

    Session = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Session), WFP_TAG);
    if (Session == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Session, sizeof(*Session));
    if (session != NULL)
    {
        Session->Flags = session->flags;
        Session->TransactionTimeout = session->txnWaitTimeoutInMSec;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    /* The handle is the id, as wide as a pointer: skip a value that is 0 or still in use
       (only possible where a pointer is narrower than the id) */
    do
    {
        Session->Id = ++WfpLastSessionId;
    } while ((ULONG_PTR)Session->Id == 0 || WfpFindSessionLocked((HANDLE)(ULONG_PTR)Session->Id) != NULL);
    InsertTailList(&WfpSessions, &Session->Link);
    KeReleaseSpinLock(&WfpLock, OldIrql);

    *engineHandle = (HANDLE)(ULONG_PTR)Session->Id;
    return STATUS_SUCCESS;
}

static
VOID
WfpCloseSessionEnums(
    _In_ UINT64 SessionId);

NTSTATUS
NTAPI
FwpmEngineClose0(
    _In_ HANDLE engineHandle)
{
    PWFP_SESSION Session;
    PWFP_PROVIDER Provider;
    PWFP_PROVIDER_CONTEXT Context;
    PWFP_SUBLAYER SubLayer;
    PWFP_CALLOUT Callout;
    PWFP_FILTER Filter;
    PLIST_ENTRY Entry;
    NTSTATUS Status;
    KIRQL OldIrql;

    WfpInitialize();

    Session = WfpFindSession(engineHandle);
    if (Session == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }

    if (Session->InTransaction)
    {
        WfpAbort();
        Session->InTransaction = FALSE;
        KeReleaseSemaphore(&WfpTransactionLock, IO_NO_INCREMENT, 1, FALSE);
    }

    if (Session->Flags & FWPM_SESSION_FLAG_DYNAMIC)
    {
        Status = WfpAcquireTransaction(Session);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }

        KeAcquireSpinLock(&WfpLock, &OldIrql);
        for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
        {
            Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
            if (Filter->OwnerSession == Session->Id)
            {
                Filter->State |= WFP_STATE_DELETE_PENDING;
            }
        }
        for (Entry = WfpCallouts.Flink; Entry != &WfpCallouts; Entry = Entry->Flink)
        {
            Callout = CONTAINING_RECORD(Entry, WFP_CALLOUT, Link);
            if (Callout->OwnerSession == Session->Id && Callout->Added)
            {
                Callout->State |= WFP_STATE_DELETE_PENDING;
            }
            else if (Callout->OwnerSession == Session->Id)
            {
                /* Kept: it no longer belongs to the closed session */
                Callout->OwnerSession = 0;
            }
        }
        for (Entry = WfpSubLayers.Flink; Entry != &WfpSubLayers; Entry = Entry->Flink)
        {
            SubLayer = CONTAINING_RECORD(Entry, WFP_SUBLAYER, Link);
            if (SubLayer->OwnerSession == Session->Id && !WfpSubLayerInUseLocked(SubLayer))
            {
                SubLayer->State |= WFP_STATE_DELETE_PENDING;
            }
            else if (SubLayer->OwnerSession == Session->Id)
            {
                /* Kept while filters use it: it no longer belongs to the closed session */
                SubLayer->OwnerSession = 0;
            }
        }
        for (Entry = WfpProviders.Flink; Entry != &WfpProviders; Entry = Entry->Flink)
        {
            Provider = CONTAINING_RECORD(Entry, WFP_PROVIDER, Link);
            if (Provider->OwnerSession == Session->Id)
            {
                Provider->State |= WFP_STATE_DELETE_PENDING;
            }
        }
        for (Entry = WfpProviderContexts.Flink; Entry != &WfpProviderContexts; Entry = Entry->Flink)
        {
            Context = CONTAINING_RECORD(Entry, WFP_PROVIDER_CONTEXT, Link);
            if (Context->OwnerSession == Session->Id)
            {
                Context->State |= WFP_STATE_DELETE_PENDING;
            }
        }
        KeReleaseSpinLock(&WfpLock, OldIrql);

        WfpCommit();
        KeReleaseSemaphore(&WfpTransactionLock, IO_NO_INCREMENT, 1, FALSE);
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    RemoveEntryList(&Session->Link);
    KeReleaseSpinLock(&WfpLock, OldIrql);
    WfpCloseSessionEnums(Session->Id);
    ExFreePoolWithTag(Session, WFP_TAG);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
FwpmTransactionBegin0(
    _In_ HANDLE engineHandle,
    _In_ UINT32 flags)
{
    PWFP_SESSION Session;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(flags);

    WfpInitialize();

    Session = WfpFindSession(engineHandle);
    if (Session == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }
    if (Session->InTransaction)
    {
        return STATUS_FWP_TXN_IN_PROGRESS;
    }

    Status = WfpAcquireTransaction(Session);
    if (NT_SUCCESS(Status))
    {
        Session->InTransaction = TRUE;
    }
    return Status;
}

NTSTATUS
NTAPI
FwpmTransactionCommit0(
    _In_ HANDLE engineHandle)
{
    PWFP_SESSION Session;
    NTSTATUS Status;

    WfpInitialize();

    Session = WfpFindSession(engineHandle);
    if (Session == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }
    if (!Session->InTransaction)
    {
        return STATUS_FWP_NO_TXN_IN_PROGRESS;
    }

    Status = WfpCommit();
    Session->InTransaction = FALSE;
    KeReleaseSemaphore(&WfpTransactionLock, IO_NO_INCREMENT, 1, FALSE);
    return Status;
}

NTSTATUS
NTAPI
FwpmTransactionAbort0(
    _In_ HANDLE engineHandle)
{
    PWFP_SESSION Session;

    WfpInitialize();

    Session = WfpFindSession(engineHandle);
    if (Session == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }
    if (!Session->InTransaction)
    {
        return STATUS_FWP_NO_TXN_IN_PROGRESS;
    }

    WfpAbort();
    Session->InTransaction = FALSE;
    KeReleaseSemaphore(&WfpTransactionLock, IO_NO_INCREMENT, 1, FALSE);
    return STATUS_SUCCESS;
}

/* ---------------- Management data of objects (names, provider), for Get and Enum ---------------- */

/* The bytes WfpMgmtFill needs for this display data and provider data, the header included */
static
NTSTATUS
WfpMgmtSize(
    _In_ const FWPM_DISPLAY_DATA0 *Display,
    _In_ const FWP_BYTE_BLOB *ProviderData,
    _Out_ PSIZE_T Size)
{
    SIZE_T Bytes = ALIGN_UP_BY(sizeof(WFP_MGMT), sizeof(UINT64)), Add;

    *Size = 0;
    if (ProviderData->size != 0 && ProviderData->data == NULL)
    {
        return STATUS_FWP_NULL_POINTER;
    }
    if (Display->name != NULL)
    {
        Bytes += (wcslen(Display->name) + 1) * sizeof(WCHAR);
    }
    if (Display->description != NULL)
    {
        Bytes += (wcslen(Display->description) + 1) * sizeof(WCHAR);
    }
    Add = ProviderData->size;
    if (Bytes > MAXULONG || Add > MAXULONG - Bytes)
    {
        return STATUS_INTEGER_OVERFLOW;
    }
    *Size = Bytes + Add;
    return STATUS_SUCCESS;
}

/* Copies them into Mgmt, which has WfpMgmtSize bytes. The caller's memory may be paged: call at
   PASSIVE_LEVEL, without WfpLock. */
static
VOID
WfpMgmtFill(
    _Out_ PWFP_MGMT Mgmt,
    _In_ const FWPM_DISPLAY_DATA0 *Display,
    _In_ UINT32 Flags,
    _In_opt_ const GUID *ProviderKey,
    _In_ const FWP_BYTE_BLOB *ProviderData)
{
    PUCHAR Cursor = (PUCHAR)Mgmt + ALIGN_UP_BY(sizeof(WFP_MGMT), sizeof(UINT64));

    RtlZeroMemory(Mgmt, sizeof(*Mgmt));
    InitializeListHead(&Mgmt->Link);
    Mgmt->Flags = Flags;
    if (ProviderKey != NULL)
    {
        Mgmt->HasProvider = TRUE;
        Mgmt->ProviderKey = *ProviderKey;
    }
    if (Display->name != NULL)
    {
        Mgmt->NameBytes = (ULONG)((wcslen(Display->name) + 1) * sizeof(WCHAR));
        Mgmt->Name = (PWSTR)Cursor;
        RtlCopyMemory(Cursor, Display->name, Mgmt->NameBytes);
        Cursor += Mgmt->NameBytes;
    }
    if (Display->description != NULL)
    {
        Mgmt->DescriptionBytes = (ULONG)((wcslen(Display->description) + 1) * sizeof(WCHAR));
        Mgmt->Description = (PWSTR)Cursor;
        RtlCopyMemory(Cursor, Display->description, Mgmt->DescriptionBytes);
        Cursor += Mgmt->DescriptionBytes;
    }
    if (ProviderData->size != 0)
    {
        Mgmt->ProviderData.size = ProviderData->size;
        Mgmt->ProviderData.data = Cursor;
        RtlCopyMemory(Cursor, ProviderData->data, ProviderData->size);
    }
}

/* What WfpMgmtOut appends after an FWPM_*0 structure: the provider key, the name, the
   description and the provider data. An object added without a name (the built-in universal
   sublayer, objects of the boot-time store) is given an empty one: on Windows every object has a
   name (FWP_E_NULL_DISPLAY_NAME), and its readers may rely on that. */
static
SIZE_T
WfpMgmtOutSize(
    _In_opt_ const WFP_MGMT *Mgmt)
{
    SIZE_T Size;

    if (Mgmt == NULL)
    {
        return ALIGN_UP_BY(sizeof(WCHAR), sizeof(UINT64));
    }
    Size = Mgmt->HasProvider ? sizeof(GUID) : 0;
    Size += Mgmt->NameBytes != 0 ? Mgmt->NameBytes : sizeof(WCHAR);
    Size += Mgmt->DescriptionBytes + Mgmt->ProviderData.size;
    return ALIGN_UP_BY(Size, sizeof(UINT64));
}

/* Cursor is 8-aligned, and moves by WfpMgmtOutSize(Mgmt) */
static
VOID
WfpMgmtOut(
    _In_opt_ const WFP_MGMT *Mgmt,
    _Out_ FWPM_DISPLAY_DATA0 *Display,
    _Out_ GUID **ProviderKey,
    _Out_ FWP_BYTE_BLOB *ProviderData,
    _Inout_ PUCHAR *Cursor)
{
    PUCHAR Start = *Cursor, Next = *Cursor;

    *ProviderKey = NULL;
    RtlZeroMemory(ProviderData, sizeof(*ProviderData));
    RtlZeroMemory(Display, sizeof(*Display));

    if (Mgmt != NULL && Mgmt->HasProvider)
    {
        *ProviderKey = (GUID *)Next;
        **ProviderKey = Mgmt->ProviderKey;
        Next += sizeof(GUID);
    }
    Display->name = (PWSTR)Next;
    if (Mgmt != NULL && Mgmt->NameBytes != 0)
    {
        RtlCopyMemory(Next, Mgmt->Name, Mgmt->NameBytes);
        Next += Mgmt->NameBytes;
    }
    else
    {
        *(PWCHAR)Next = UNICODE_NULL;
        Next += sizeof(WCHAR);
    }
    if (Mgmt != NULL && Mgmt->DescriptionBytes != 0)
    {
        Display->description = (PWSTR)Next;
        RtlCopyMemory(Next, Mgmt->Description, Mgmt->DescriptionBytes);
        Next += Mgmt->DescriptionBytes;
    }
    if (Mgmt != NULL && Mgmt->ProviderData.size != 0)
    {
        ProviderData->size = Mgmt->ProviderData.size;
        ProviderData->data = Next;
        RtlCopyMemory(Next, Mgmt->ProviderData.data, Mgmt->ProviderData.size);
    }
    *Cursor = Start + WfpMgmtOutSize(Mgmt);
}

static
SIZE_T
WfpProviderContextOutSize(
    _In_ const WFP_PROVIDER_CONTEXT *Context)
{
    /* the structure, the management fields behind it, then the blob descriptor and its bytes */
    return ALIGN_UP_BY(sizeof(FWPM_PROVIDER_CONTEXT0), sizeof(UINT64)) +
           WfpMgmtOutSize(Context->Mgmt) +
           ALIGN_UP_BY(sizeof(FWP_BYTE_BLOB), sizeof(UINT64)) +
           ALIGN_UP_BY(Context->DataBytes, sizeof(UINT64));
}

static
VOID
WfpProviderContextOut(
    _In_ const WFP_PROVIDER_CONTEXT *Context,
    _Out_ FWPM_PROVIDER_CONTEXT0 *Out)
{
    FWP_BYTE_BLOB *Blob;
    PUCHAR Cursor;

    RtlZeroMemory(Out, sizeof(*Out));
    Out->providerContextKey = Context->Key;
    Out->type = Context->Type;
    Out->providerContextId = Context->Id;
    Cursor = (PUCHAR)Out + ALIGN_UP_BY(sizeof(FWPM_PROVIDER_CONTEXT0), sizeof(UINT64));
    WfpMgmtOut(Context->Mgmt, &Out->displayData, &Out->providerKey, &Out->providerData, &Cursor);

    /* The blob the caller reads is a descriptor plus the bytes, both inside the one allocation
     * the caller frees with FwpmFreeMemory0, so the data cannot outlive the structure. */
    Blob = (FWP_BYTE_BLOB *)Cursor;
    Cursor += ALIGN_UP_BY(sizeof(FWP_BYTE_BLOB), sizeof(UINT64));
    Blob->size = Context->DataBytes;
    Blob->data = (Context->DataBytes != 0) ? Cursor : NULL;
    if (Context->DataBytes != 0)
    {
        RtlCopyMemory(Cursor, Context->Data, Context->DataBytes);
    }
    Out->dataBuffer = Blob;
}

NTSTATUS
NTAPI
FwpmProviderContextGetById0(
    _In_ HANDLE engineHandle,
    _In_ UINT64 id,
    _Outptr_ FWPM_PROVIDER_CONTEXT0 **providerContext)
{
    PWFP_PROVIDER_CONTEXT Context;
    FWPM_PROVIDER_CONTEXT0 *Copy = NULL;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    if (providerContext == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* The caller pointer is deliberately NOT cleared up front. Measured on Windows 11 26100: a
     * read that fails leaves it exactly as the caller left it, so a caller that keeps its own
     * sentinel there can still tell the call never wrote. */
    WfpInitialize();
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (WfpFindSessionLocked(engineHandle) == NULL)
    {
        Status = STATUS_INVALID_HANDLE;
    }
    else if ((Context = WfpFindProviderContextByIdLocked(id)) == NULL)
    {
        Status = STATUS_FWP_PROVIDER_CONTEXT_NOT_FOUND;
    }
    else
    {
        Copy = ExAllocatePoolWithTag(NonPagedPoolNx, WfpProviderContextOutSize(Context), WFP_TAG);
        if (Copy == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            WfpProviderContextOut(Context, Copy);
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (NT_SUCCESS(Status))
    {
        *providerContext = Copy;
    }
    return Status;
}

NTSTATUS
NTAPI
FwpmProviderContextDeleteById0(
    _In_ HANDLE engineHandle,
    _In_ UINT64 id)
{
    PWFP_PROVIDER_CONTEXT Context;
    PWFP_SESSION Session;
    BOOLEAN Implicit;
    NTSTATUS Status;
    KIRQL OldIrql;

    Status = WfpBeginOperation(engineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Context = WfpFindProviderContextByIdLocked(id);
    if (Context == NULL)
    {
        Status = STATUS_FWP_PROVIDER_CONTEXT_NOT_FOUND;
    }
    else
    {
        Context->State |= WFP_STATE_DELETE_PENDING;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    return WfpEndOperation(Implicit, Status);
}

NTSTATUS
NTAPI
FwpmProviderAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_PROVIDER0 *provider,
    _In_opt_ PSECURITY_DESCRIPTOR sd)
{
    PWFP_PROVIDER Provider;
    PWFP_SESSION Session;
    SIZE_T Header, MgmtSize, ServiceBytes = 0, Total;
    BOOLEAN Implicit;
    NTSTATUS Status;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(sd);

    if (provider == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Measured before the operation begins, so a malformed blob is refused without an implicit
     * transaction to abort. The memory of the caller may be paged, so this runs at PASSIVE_LEVEL
     * and without WfpLock, as in every other Add. */
    Status = WfpMgmtSize(&provider->displayData, &provider->providerData, &MgmtSize);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }
    if (provider->serviceName != NULL)
    {
        ServiceBytes = (wcslen(provider->serviceName) + 1) * sizeof(WCHAR);
    }

    Status = WfpBeginOperation(engineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Header = ALIGN_UP_BY(sizeof(*Provider), sizeof(UINT64));

    /* WfpMgmtSize bounds MgmtSize only at MAXULONG, which on a 32-bit kernel is the whole of
     * SIZE_T, and the provider data size folded into it is the caller's UINT32. This sum can
     * therefore wrap and hand back a block far smaller than WfpMgmtFill and the service-name
     * copy below go on to fill. The caller chooses that length, so it is a pool overflow
     * reachable from user mode rather than merely a short allocation. Check each addition and
     * refuse; ntintsafe.h carries no RtlSizeTAdd in this tree, so the checks are written out,
     * with the status WfpMgmtSize already uses for the same thing above. */
    if ((MgmtSize > (SIZE_T)-1 - Header) || (ServiceBytes > (SIZE_T)-1 - (Header + MgmtSize)))
    {
        return WfpEndOperation(Implicit, STATUS_INTEGER_OVERFLOW);
    }
    Total = Header + MgmtSize + ServiceBytes;
    Provider = ExAllocatePoolWithTag(NonPagedPoolNx, Total, WFP_TAG);
    if (Provider == NULL)
    {
        return WfpEndOperation(Implicit, STATUS_INSUFFICIENT_RESOURCES);
    }

    RtlZeroMemory(Provider, sizeof(*Provider));
    Provider->Key = provider->providerKey;
    Provider->Mgmt = (PWFP_MGMT)((PUCHAR)Provider + Header);
    /* A provider is not owned by another provider: it has no providerKey of its own to record. */
    WfpMgmtFill(Provider->Mgmt, &provider->displayData, provider->flags, NULL,
                &provider->providerData);
    if (ServiceBytes != 0)
    {
        Provider->ServiceNameBytes = (ULONG)ServiceBytes;
        Provider->ServiceName = (PWSTR)((PUCHAR)Provider + Header + MgmtSize);
        RtlCopyMemory(Provider->ServiceName, provider->serviceName, ServiceBytes);
    }
    Provider->State = WFP_STATE_UNCOMMITTED;
    Provider->OwnerSession = (Session->Flags & FWPM_SESSION_FLAG_DYNAMIC) ? Session->Id : 0;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (WfpFindProviderLocked(&Provider->Key) != NULL)
    {
        Status = STATUS_FWP_ALREADY_EXISTS;
    }
    else
    {
        InsertTailList(&WfpProviders, &Provider->Link);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Provider, WFP_TAG);
    }
    return WfpEndOperation(Implicit, Status);
}

NTSTATUS
NTAPI
FwpmProviderContextAdd3(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_PROVIDER_CONTEXT3 *providerContext,
    _In_opt_ PSECURITY_DESCRIPTOR sd,
    _Out_opt_ UINT64 *id)
{
    PWFP_PROVIDER_CONTEXT Context;
    PWFP_SESSION Session;
    SIZE_T Header, MgmtSize, DataBytes, Total;
    UINT64 NewId = 0;
    BOOLEAN Implicit;
    NTSTATUS Status;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(sd);

    if (providerContext == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Only the general context is stored with its payload. The IPsec and IKE types carry policy
     * structures this engine does not copy yet, and keeping one without its policy would repeat
     * the very fault this change removes: an add that reports success and stores nothing. It is
     * refused instead, so a caller is told. That is a divergence, and a known one: the measured
     * system accepts those types and stores the policy. */
    if (providerContext->type != FWPM_GENERAL_CONTEXT)
    {
        return STATUS_NOT_SUPPORTED;
    }
    /* Measured on Windows 11 26100: a general context with no dataBuffer at all is refused with
     * FWP_E_NULL_POINTER - the same status as a null IPsec policy, not INVALID_PARAMETER - and the
     * id output is left alone. */
    if (providerContext->dataBuffer == NULL)
    {
        return STATUS_FWP_NULL_POINTER;
    }
    DataBytes = providerContext->dataBuffer->size;
    /* Chosen, not copied: a size with no data behind it is not validated there for a kernel
     * caller, which faults inside the add instead, so there is no answer to match. */
    if ((DataBytes != 0) && (providerContext->dataBuffer->data == NULL))
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Measured before the operation begins, so a malformed blob is refused without an implicit
     * transaction to abort, as in every other Add. */
    Status = WfpMgmtSize(&providerContext->displayData, &providerContext->providerData, &MgmtSize);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = WfpBeginOperation(engineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Header = ALIGN_UP_BY(sizeof(*Context), sizeof(UINT64));

    /* WfpMgmtSize bounds MgmtSize only at MAXULONG, and DataBytes is the caller's UINT32, so
     * on a 32-bit kernel this sum can wrap: SIZE_T is four bytes there, and the wrap returns a
     * block far smaller than the copy below fills. The caller chooses that length, so it is a
     * pool overflow reachable from user mode rather than merely a short allocation. Check each
     * addition and refuse; ntintsafe.h carries no RtlSizeTAdd in this tree, so the checks are
     * written out, with the status WfpMgmtSize already uses for the same thing above. */
    if ((MgmtSize > (SIZE_T)-1 - Header) || (DataBytes > (SIZE_T)-1 - (Header + MgmtSize)))
    {
        return WfpEndOperation(Implicit, STATUS_INTEGER_OVERFLOW);
    }
    Total = Header + MgmtSize + DataBytes;
    Context = ExAllocatePoolWithTag(NonPagedPoolNx, Total, WFP_TAG);
    if (Context == NULL)
    {
        return WfpEndOperation(Implicit, STATUS_INSUFFICIENT_RESOURCES);
    }

    RtlZeroMemory(Context, sizeof(*Context));
    Context->Key = providerContext->providerContextKey;
    Context->Type = providerContext->type;
    Context->Mgmt = (PWFP_MGMT)((PUCHAR)Context + Header);
    WfpMgmtFill(Context->Mgmt, &providerContext->displayData, providerContext->flags,
                providerContext->providerKey, &providerContext->providerData);
    /* A zero-length blob is a stored value there and not an absence, so it is kept as one: the
     * record carries size 0 with no data pointer, and the read gives that back. */
    Context->DataBytes = (ULONG)DataBytes;
    Context->Data = (DataBytes != 0) ? (PUCHAR)Context + Header + MgmtSize : NULL;
    if (DataBytes != 0)
    {
        RtlCopyMemory(Context->Data, providerContext->dataBuffer->data, DataBytes);
    }
    Context->State = WFP_STATE_UNCOMMITTED;
    Context->OwnerSession = (Session->Flags & FWPM_SESSION_FLAG_DYNAMIC) ? Session->Id : 0;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (WfpFindProviderContextLocked(&Context->Key) != NULL)
    {
        Status = STATUS_FWP_ALREADY_EXISTS;
    }
    else
    {
        /* One counter for the engine, taken under the engine lock, so two sessions adding at the
         * same moment cannot be handed the same id; and never reused, so an id kept across a
         * delete names nothing rather than naming whatever was added next. */
        Context->Id = ++WfpNextProviderContextId;
        NewId = Context->Id;
        InsertTailList(&WfpProviderContexts, &Context->Link);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Context, WFP_TAG);
    }
    else if (id != NULL)
    {
        /* Written only on success and outside the lock: a caller that passed a poisoned id keeps
         * its own value when the add fails, and the write cannot fault at DISPATCH_LEVEL. */
        *id = NewId;
    }
    return WfpEndOperation(Implicit, Status);
}

NTSTATUS
NTAPI
FwpmProviderDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key)
{
    PWFP_PROVIDER Provider;
    PWFP_SESSION Session;
    BOOLEAN Implicit;
    NTSTATUS Status;
    KIRQL OldIrql;

    if (key == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Status = WfpBeginOperation(engineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Provider = WfpFindProviderLocked(key);
    if (Provider == NULL)
    {
        Status = STATUS_FWP_PROVIDER_NOT_FOUND;
    }
    else
    {
        Provider->State |= WFP_STATE_DELETE_PENDING;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    return WfpEndOperation(Implicit, Status);
}

NTSTATUS
NTAPI
FwpmSubLayerAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_SUBLAYER0 *subLayer,
    _In_opt_ PSECURITY_DESCRIPTOR sd)
{
    PWFP_SUBLAYER SubLayer;
    PWFP_SESSION Session;
    BOOLEAN Implicit;
    NTSTATUS Status;
    SIZE_T MgmtSize;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(sd);

    if (subLayer == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Status = WfpMgmtSize(&subLayer->displayData, &subLayer->providerData, &MgmtSize);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = WfpBeginOperation(engineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    SubLayer = ExAllocatePoolWithTag(NonPagedPoolNx, ALIGN_UP_BY(sizeof(*SubLayer), sizeof(UINT64)) + MgmtSize, WFP_TAG);
    if (SubLayer == NULL)
    {
        return WfpEndOperation(Implicit, STATUS_INSUFFICIENT_RESOURCES);
    }

    RtlZeroMemory(SubLayer, sizeof(*SubLayer));
    SubLayer->Mgmt = (PWFP_MGMT)((PUCHAR)SubLayer + ALIGN_UP_BY(sizeof(*SubLayer), sizeof(UINT64)));
    WfpMgmtFill(SubLayer->Mgmt, &subLayer->displayData, subLayer->flags, subLayer->providerKey, &subLayer->providerData);
    SubLayer->Key = subLayer->subLayerKey;
    SubLayer->Weight = subLayer->weight;
    SubLayer->State = WFP_STATE_UNCOMMITTED;
    SubLayer->OwnerSession = (Session->Flags & FWPM_SESSION_FLAG_DYNAMIC) ? Session->Id : 0;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (subLayer->providerKey != NULL && WfpFindProviderLocked(subLayer->providerKey) == NULL)
    {
        Status = STATUS_FWP_PROVIDER_NOT_FOUND;
    }
    else if (WfpFindSubLayerLocked(&SubLayer->Key) != NULL)
    {
        Status = STATUS_FWP_ALREADY_EXISTS;
    }
    else
    {
        InsertTailList(&WfpSubLayers, &SubLayer->Link);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(SubLayer, WFP_TAG);
    }
    return WfpEndOperation(Implicit, Status);
}

NTSTATUS
NTAPI
FwpmSubLayerDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key)
{
    PWFP_SUBLAYER SubLayer;
    PWFP_SESSION Session;
    BOOLEAN Implicit;
    NTSTATUS Status;
    KIRQL OldIrql;

    if (key == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Status = WfpBeginOperation(engineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    SubLayer = WfpFindSubLayerLocked(key);
    if (SubLayer == NULL)
    {
        Status = STATUS_FWP_SUBLAYER_NOT_FOUND;
    }
    else if (SubLayer == &WfpUniversalSubLayer)
    {
        Status = STATUS_FWP_BUILTIN_OBJECT;
    }
    else if (WfpSubLayerInUseLocked(SubLayer))
    {
        Status = STATUS_FWP_IN_USE;
    }
    else
    {
        SubLayer->State |= WFP_STATE_DELETE_PENDING;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    return WfpEndOperation(Implicit, Status);
}

NTSTATUS
NTAPI
FwpmCalloutAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_CALLOUT0 *callout,
    _In_opt_ PSECURITY_DESCRIPTOR sd,
    _Out_opt_ UINT32 *id)
{
    PWFP_CALLOUT Callout, New;
    PWFP_SESSION Session;
    PWFP_MGMT Mgmt;
    BOOLEAN Implicit;
    UINT16 LayerId;
    NTSTATUS Status;
    SIZE_T MgmtSize;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(sd);

    if (callout == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Status = WfpMgmtSize(&callout->displayData, &callout->providerData, &MgmtSize);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = WfpBeginOperation(engineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    if (!WfpFindLayer(&callout->applicableLayer, &LayerId))
    {
        return WfpEndOperation(Implicit, STATUS_FWP_LAYER_NOT_FOUND);
    }

    New = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*New), WFP_TAG);
    Mgmt = ExAllocatePoolWithTag(NonPagedPoolNx, MgmtSize, WFP_TAG);
    if (New == NULL || Mgmt == NULL)
    {
        if (New != NULL)
        {
            ExFreePoolWithTag(New, WFP_TAG);
        }
        if (Mgmt != NULL)
        {
            ExFreePoolWithTag(Mgmt, WFP_TAG);
        }
        return WfpEndOperation(Implicit, STATUS_INSUFFICIENT_RESOURCES);
    }
    RtlZeroMemory(New, sizeof(*New));
    New->Key = callout->calloutKey;
    WfpMgmtFill(Mgmt, &callout->displayData, callout->flags, callout->providerKey, &callout->providerData);

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Callout = WfpFindCalloutByKeyLocked(&callout->calloutKey);
    if (callout->providerKey != NULL && WfpFindProviderLocked(callout->providerKey) == NULL)
    {
        Status = STATUS_FWP_PROVIDER_NOT_FOUND;
    }
    else if (Callout != NULL && Callout->Added)
    {
        Status = STATUS_FWP_ALREADY_EXISTS;
    }
    else
    {
        if (Callout == NULL)
        {
            Callout = New;
            New = NULL;
            Callout->Id = ++WfpNextCalloutId;
            InsertTailList(&WfpCallouts, &Callout->Link);
        }
        Callout->References++;
        Callout->Added = TRUE;
        Callout->State = WFP_STATE_UNCOMMITTED;
        Callout->LayerId = LayerId;
        ASSERT(Callout->Mgmt == NULL);
        Callout->Mgmt = Mgmt;
        Mgmt = NULL;
        Callout->OwnerSession = (Session->Flags & FWPM_SESSION_FLAG_DYNAMIC) ? Session->Id : 0;
        if (id != NULL)
        {
            *id = Callout->Id;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (New != NULL)
    {
        ExFreePoolWithTag(New, WFP_TAG);
    }
    if (Mgmt != NULL)
    {
        ExFreePoolWithTag(Mgmt, WFP_TAG);
    }
    return WfpEndOperation(Implicit, Status);
}

static
NTSTATUS
WfpDeleteCallout(
    _In_ HANDLE EngineHandle,
    _In_opt_ const GUID *Key,
    _In_ UINT32 Id)
{
    PWFP_CALLOUT Callout;
    PWFP_SESSION Session;
    PWFP_FILTER Filter;
    PLIST_ENTRY Entry;
    BOOLEAN Implicit;
    NTSTATUS Status;
    KIRQL OldIrql;

    Status = WfpBeginOperation(EngineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Callout = Key != NULL ? WfpFindCalloutByKeyLocked(Key) : WfpFindCalloutById(Id);
    if (Callout == NULL || !Callout->Added || (Callout->State & WFP_STATE_DELETE_PENDING))
    {
        Status = STATUS_FWP_CALLOUT_NOT_FOUND;
    }
    else
    {
        for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
        {
            Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
            if (Filter->Callout == Callout && !(Filter->State & WFP_STATE_DELETE_PENDING))
            {
                Status = STATUS_FWP_IN_USE;
                break;
            }
        }
        if (NT_SUCCESS(Status))
        {
            Callout->State |= WFP_STATE_DELETE_PENDING;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    return WfpEndOperation(Implicit, Status);
}

NTSTATUS
NTAPI
FwpmCalloutDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key)
{
    if (key == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    return WfpDeleteCallout(engineHandle, key, 0);
}

NTSTATUS
NTAPI
FwpmCalloutDeleteById0(
    _In_ HANDLE engineHandle,
    _In_ UINT32 id)
{
    return WfpDeleteCallout(engineHandle, NULL, id);
}

/* The condition fields that hold a user or a machine (fwpmk.h values; the GUIDs are not
   instantiated in this driver) */
static const GUID WfpConditionAleUserId =
    { 0xaf043a0a, 0xb34d, 0x4f86, { 0x97, 0x9c, 0xc9, 0x03, 0x71, 0xaf, 0x6e, 0x66 } };
static const GUID WfpConditionAleRemoteUserId =
    { 0xf63073b7, 0x0189, 0x4ab0, { 0x95, 0xa4, 0x61, 0x23, 0xcb, 0xfa, 0xb8, 0x62 } };
static const GUID WfpConditionAleRemoteMachineId =
    { 0x1aa47f51, 0x7f93, 0x4508, { 0xa2, 0x71, 0x81, 0xab, 0xb0, 0x0c, 0x9c, 0xab } };

/* A security descriptor condition is checked with an access check, so it has to be on a field
   that holds a user or machine, be a valid self-relative descriptor and only be compared for
   (in)equality */
static
NTSTATUS
WfpValidateSecurityCondition(
    _In_ const FWPM_FILTER_CONDITION0 *Condition)
{
    const FWP_BYTE_BLOB *Sd = Condition->conditionValue.sd;
    BOOLEAN Valid;

    if (Condition->conditionValue.type != FWP_SECURITY_DESCRIPTOR_TYPE)
    {
        return STATUS_SUCCESS;
    }
    if (!IsEqualGUID(&Condition->fieldKey, &WfpConditionAleUserId) &&
        !IsEqualGUID(&Condition->fieldKey, &WfpConditionAleRemoteUserId) &&
        !IsEqualGUID(&Condition->fieldKey, &WfpConditionAleRemoteMachineId))
    {
        return STATUS_FWP_TYPE_MISMATCH;
    }
    if (Condition->matchType != FWP_MATCH_EQUAL && Condition->matchType != FWP_MATCH_NOT_EQUAL)
    {
        return STATUS_FWP_MATCH_TYPE_MISMATCH;
    }
    if (Sd->data == NULL || Sd->size < sizeof(SECURITY_DESCRIPTOR_RELATIVE))
    {
        return STATUS_INVALID_PARAMETER;
    }
    Valid = RtlValidRelativeSecurityDescriptor((PSECURITY_DESCRIPTOR)Sd->data, Sd->size, 0);
#ifndef WFP_PEND_NO_RUST
    /* The Rust check decides with the C one: both must accept, and a disagreement is logged */
    if (wfp_sd_valid_relative(Sd->data, Sd->size) != (Valid ? 1 : 0))
    {
        DPRINT1("WFP: security descriptor condition: the Rust and C checks disagree (C %u)\n", Valid);
        Valid = FALSE;
    }
#endif
    return Valid ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static
NTSTATUS
WfpValueSize(
    _In_ FWP_DATA_TYPE Type,
    _In_ const FWP_CONDITION_VALUE0 *Value,
    _Out_ PSIZE_T Size)
{
    NTSTATUS Status;
    SIZE_T Low, High;

    *Size = 0;
    switch (Type)
    {
        case FWP_EMPTY:
        case FWP_UINT8:
        case FWP_UINT16:
        case FWP_UINT32:
        case FWP_INT8:
        case FWP_INT16:
        case FWP_INT32:
        case FWP_FLOAT:
            return STATUS_SUCCESS;

        case FWP_UINT64:
        case FWP_INT64:
        case FWP_DOUBLE:
            *Size = sizeof(UINT64);
            break;

        case FWP_BYTE_ARRAY16_TYPE:
            *Size = sizeof(FWP_BYTE_ARRAY16);
            break;

        case FWP_BYTE_ARRAY6_TYPE:
            *Size = sizeof(FWP_BYTE_ARRAY6);
            break;

        case FWP_BYTE_BLOB_TYPE:
        case FWP_SECURITY_DESCRIPTOR_TYPE:
        case FWP_TOKEN_ACCESS_INFORMATION_TYPE:
            if (Value->byteBlob == NULL)
            {
                return STATUS_FWP_NULL_POINTER;
            }
            *Size = sizeof(FWP_BYTE_BLOB) + Value->byteBlob->size;
            break;

        case FWP_SID:
            if (Value->sid == NULL || !RtlValidSid(Value->sid))
            {
                return STATUS_FWP_NULL_POINTER;
            }
            *Size = RtlLengthSid(Value->sid);
            break;

        case FWP_UNICODE_STRING_TYPE:
            if (Value->unicodeString == NULL)
            {
                return STATUS_FWP_NULL_POINTER;
            }
            *Size = (wcslen(Value->unicodeString) + 1) * sizeof(WCHAR);
            break;

        case FWP_V4_ADDR_MASK:
            *Size = sizeof(FWP_V4_ADDR_AND_MASK);
            break;

        case FWP_V6_ADDR_MASK:
            *Size = sizeof(FWP_V6_ADDR_AND_MASK);
            break;

        case FWP_RANGE_TYPE:
            if (Value->rangeValue == NULL ||
                Value->rangeValue->valueLow.type >= FWP_SINGLE_DATA_TYPE_MAX ||
                Value->rangeValue->valueHigh.type >= FWP_SINGLE_DATA_TYPE_MAX)
            {
                return STATUS_FWP_INVALID_RANGE;
            }
            Status = WfpValueSize(Value->rangeValue->valueLow.type,
                                  (const FWP_CONDITION_VALUE0 *)&Value->rangeValue->valueLow,
                                  &Low);
            if (!NT_SUCCESS(Status))
            {
                return Status;
            }
            Status = WfpValueSize(Value->rangeValue->valueHigh.type,
                                  (const FWP_CONDITION_VALUE0 *)&Value->rangeValue->valueHigh,
                                  &High);
            if (!NT_SUCCESS(Status))
            {
                return Status;
            }
            *Size = sizeof(FWP_RANGE0) + ALIGN_UP_BY(Low, sizeof(UINT64)) + High;
            break;

        default:
            return STATUS_FWP_TYPE_MISMATCH;
    }

    if (Type != FWP_RANGE_TYPE && Value->uint64 == NULL)
    {
        return STATUS_FWP_NULL_POINTER;
    }
    *Size = ALIGN_UP_BY(*Size, sizeof(UINT64));
    return STATUS_SUCCESS;
}

static
VOID
WfpCopyValue(
    _Out_ FWP_CONDITION_VALUE0 *Target,
    _In_ const FWP_CONDITION_VALUE0 *Source,
    _Inout_ PUCHAR *Cursor)
{
    FWP_BYTE_BLOB *Blob;
    FWP_RANGE0 *Range;
    SIZE_T Size;

    *Target = *Source;
    if (!NT_SUCCESS(WfpValueSize(Source->type, Source, &Size)) || Size == 0)
    {
        return;
    }

    Target->uint64 = (UINT64 *)*Cursor;
    switch (Source->type)
    {
        case FWP_BYTE_BLOB_TYPE:
        case FWP_SECURITY_DESCRIPTOR_TYPE:
        case FWP_TOKEN_ACCESS_INFORMATION_TYPE:
            Blob = (FWP_BYTE_BLOB *)*Cursor;
            Blob->size = Source->byteBlob->size;
            Blob->data = (UINT8 *)(Blob + 1);
            RtlCopyMemory(Blob->data, Source->byteBlob->data, Blob->size);
            *Cursor += Size;
            break;

        case FWP_SID:
            RtlCopyMemory(*Cursor, Source->sid, RtlLengthSid(Source->sid));
            *Cursor += Size;
            break;

        case FWP_UNICODE_STRING_TYPE:
            RtlCopyMemory(*Cursor, Source->unicodeString, (wcslen(Source->unicodeString) + 1) * sizeof(WCHAR));
            *Cursor += Size;
            break;

        case FWP_RANGE_TYPE:
            Range = (FWP_RANGE0 *)*Cursor;
            *Cursor += sizeof(FWP_RANGE0);
            WfpCopyValue((FWP_CONDITION_VALUE0 *)&Range->valueLow,
                         (const FWP_CONDITION_VALUE0 *)&Source->rangeValue->valueLow,
                         Cursor);
            WfpCopyValue((FWP_CONDITION_VALUE0 *)&Range->valueHigh,
                         (const FWP_CONDITION_VALUE0 *)&Source->rangeValue->valueHigh,
                         Cursor);
            *Cursor = (PUCHAR)Range + Size;
            break;

        case FWP_UINT64:
        case FWP_INT64:
        case FWP_DOUBLE:
            RtlCopyMemory(*Cursor, Source->uint64, sizeof(UINT64));
            *Cursor += Size;
            break;

        case FWP_BYTE_ARRAY16_TYPE:
            RtlCopyMemory(*Cursor, Source->byteArray16, sizeof(FWP_BYTE_ARRAY16));
            *Cursor += Size;
            break;

        case FWP_BYTE_ARRAY6_TYPE:
            RtlCopyMemory(*Cursor, Source->byteArray6, sizeof(FWP_BYTE_ARRAY6));
            *Cursor += Size;
            break;

        case FWP_V4_ADDR_MASK:
            RtlCopyMemory(*Cursor, Source->v4AddrMask, sizeof(FWP_V4_ADDR_AND_MASK));
            *Cursor += Size;
            break;

        default:
            RtlCopyMemory(*Cursor, Source->v6AddrMask, sizeof(FWP_V6_ADDR_AND_MASK));
            *Cursor += Size;
            break;
    }
}

static
BOOLEAN
WfpFilterPrecedes(
    _In_ PWFP_FILTER Filter,
    _In_ PWFP_FILTER Other)
{
    if (Filter->SubLayer == Other->SubLayer)
    {
        return Filter->Weight > Other->Weight;
    }
    if (Filter->SubLayer->Weight != Other->SubLayer->Weight)
    {
        return Filter->SubLayer->Weight > Other->SubLayer->Weight;
    }
    return (ULONG_PTR)Filter->SubLayer > (ULONG_PTR)Other->SubLayer;
}

static
VOID
WfpInsertFilterLocked(
    _In_ PWFP_FILTER Filter)
{
    PWFP_FILTER Other;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
    {
        Other = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
        if (Other->LayerId == Filter->LayerId && WfpFilterPrecedes(Filter, Other))
        {
            break;
        }
    }
    InsertTailList(Entry, &Filter->Link);
}

NTSTATUS
NTAPI
FwpmFilterAdd0(
    _In_ HANDLE engineHandle,
    _In_ const FWPM_FILTER0 *filter,
    _In_opt_ PSECURITY_DESCRIPTOR sd,
    _Out_opt_ UINT64 *id)
{
    static const GUID Zero;
    PWFP_SESSION Session;
    PWFP_SUBLAYER SubLayer;
    PWFP_CALLOUT Callout = NULL;
    PWFP_FILTER Filter, Other;
    PLIST_ENTRY Entry;
    BOOLEAN Implicit, IsCallout;
    UINT16 LayerId, FieldId;
    SIZE_T Size, ValueSize;
    PUCHAR Cursor;
    UINT64 Weight;
    NTSTATUS Status;
    SIZE_T MgmtSize, MgmtOffset;
    KIRQL OldIrql;
    ULONG Index;

    UNREFERENCED_PARAMETER(sd);

    if (filter == NULL || (filter->numFilterConditions != 0 && filter->filterCondition == NULL))
    {
        return STATUS_INVALID_PARAMETER;
    }

    Status = WfpMgmtSize(&filter->displayData, &filter->providerData, &MgmtSize);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = WfpBeginOperation(engineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    if (!WfpFindLayer(&filter->layerKey, &LayerId))
    {
        return WfpEndOperation(Implicit, STATUS_FWP_LAYER_NOT_FOUND);
    }

    switch (filter->action.type)
    {
        case FWP_ACTION_BLOCK:
        case FWP_ACTION_PERMIT:
            IsCallout = FALSE;
            break;

        case FWP_ACTION_CALLOUT_TERMINATING:
        case FWP_ACTION_CALLOUT_INSPECTION:
        case FWP_ACTION_CALLOUT_UNKNOWN:
            IsCallout = TRUE;
            break;

        default:
            return WfpEndOperation(Implicit, STATUS_FWP_INVALID_ACTION_TYPE);
    }

    switch (filter->weight.type)
    {
        case FWP_EMPTY:
            Weight = (UINT64)filter->numFilterConditions << 32;
            break;

        case FWP_UINT8:
            if (filter->weight.uint8 > 15)
            {
                return WfpEndOperation(Implicit, STATUS_FWP_INVALID_WEIGHT);
            }
            Weight = ((UINT64)filter->weight.uint8 << 60) | ((UINT64)filter->numFilterConditions << 32);
            break;

        case FWP_UINT64:
            if (filter->weight.uint64 == NULL)
            {
                return WfpEndOperation(Implicit, STATUS_FWP_NULL_POINTER);
            }
            Weight = *filter->weight.uint64;
            break;

        default:
            return WfpEndOperation(Implicit, STATUS_FWP_INVALID_WEIGHT);
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    SubLayer = IsEqualGUID(&filter->subLayerKey, &Zero) ? &WfpUniversalSubLayer : WfpFindSubLayerLocked(&filter->subLayerKey);
    if (SubLayer == NULL)
    {
        Status = STATUS_FWP_SUBLAYER_NOT_FOUND;
    }
    else if (IsCallout)
    {
        Callout = WfpFindCalloutByKeyLocked(&filter->action.calloutKey);
        if (Callout == NULL || !Callout->Added || (Callout->State & WFP_STATE_DELETE_PENDING))
        {
            Callout = NULL;
            Status = STATUS_FWP_CALLOUT_NOT_FOUND;
        }
        else if (Callout->LayerId != LayerId)
        {
            Callout = NULL;
            Status = STATUS_FWP_INCOMPATIBLE_LAYER;
        }
        else
        {
            Callout->References++;
        }
    }
    if (NT_SUCCESS(Status) && filter->providerKey != NULL && WfpFindProviderLocked(filter->providerKey) == NULL)
    {
        Status = STATUS_FWP_PROVIDER_NOT_FOUND;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (NT_SUCCESS(Status) && (filter->flags & FWPM_FILTER_FLAG_HAS_PROVIDER_CONTEXT))
    {
        Status = STATUS_FWP_PROVIDER_CONTEXT_NOT_FOUND;
    }

    Size = sizeof(*Filter) + filter->numFilterConditions * sizeof(FWPS_FILTER_CONDITION0);
    for (Index = 0; NT_SUCCESS(Status) && Index < filter->numFilterConditions; Index++)
    {
        if (!WfpFindField(LayerId, &filter->filterCondition[Index].fieldKey, &FieldId))
        {
            Status = STATUS_FWP_CONDITION_NOT_FOUND;
        }
        else if (filter->filterCondition[Index].matchType >= FWP_MATCH_TYPE_MAX)
        {
            Status = STATUS_FWP_MATCH_TYPE_MISMATCH;
        }
        else
        {
            Status = WfpValueSize(filter->filterCondition[Index].conditionValue.type,
                                  &filter->filterCondition[Index].conditionValue,
                                  &ValueSize);
            Size += ValueSize;
            if (NT_SUCCESS(Status))
            {
                Status = WfpValidateSecurityCondition(&filter->filterCondition[Index]);
            }
        }
    }

    Filter = NULL;
    MgmtOffset = ALIGN_UP_BY(Size, sizeof(UINT64));
    Size = MgmtOffset + MgmtSize;
    if (NT_SUCCESS(Status))
    {
        Filter = ExAllocatePoolWithTag(NonPagedPoolNx, Size, WFP_TAG);
        if (Filter == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    if (!NT_SUCCESS(Status))
    {
        if (Callout != NULL)
        {
            WfpDereferenceCallout(Callout);
        }
        return WfpEndOperation(Implicit, Status);
    }

    RtlZeroMemory(Filter, Size);
    Filter->References = 1;
    Filter->Mgmt = (PWFP_MGMT)((PUCHAR)Filter + MgmtOffset);
    WfpMgmtFill(Filter->Mgmt, &filter->displayData, filter->flags, filter->providerKey, &filter->providerData);
    Filter->Key = filter->filterKey;
    if (IsEqualGUID(&Filter->Key, &Zero))
    {
        ExUuidCreate(&Filter->Key);
    }
    Filter->LayerId = LayerId;
    Filter->State = WFP_STATE_UNCOMMITTED;
    Filter->OwnerSession = (Session->Flags & FWPM_SESSION_FLAG_DYNAMIC) ? Session->Id : 0;
    Filter->SubLayer = SubLayer;
    Filter->Callout = Callout;
    Filter->Weight = Weight;
    Filter->Flags = filter->flags;
    Filter->Runtime.weight.type = FWP_UINT64;
    Filter->Runtime.weight.uint64 = &Filter->Weight;
    Filter->Runtime.subLayerWeight = SubLayer->Weight;
    Filter->Runtime.flags = (filter->flags & FWPM_FILTER_FLAG_CLEAR_ACTION_RIGHT) ? FWPS_FILTER_FLAG_CLEAR_ACTION_RIGHT : 0;
    Filter->Runtime.numFilterConditions = filter->numFilterConditions;
    Filter->Runtime.filterCondition = (FWPS_FILTER_CONDITION0 *)(Filter + 1);
    Filter->Runtime.action.type = filter->action.type;
    Filter->Runtime.action.calloutId = Callout != NULL ? Callout->Id : 0;
    Filter->Runtime.context = filter->rawContext;

    Cursor = (PUCHAR)(Filter->Runtime.filterCondition + filter->numFilterConditions);
    for (Index = 0; Index < filter->numFilterConditions; Index++)
    {
        WfpFindField(LayerId, &filter->filterCondition[Index].fieldKey, &FieldId);
        Filter->Runtime.filterCondition[Index].fieldId = FieldId;
        Filter->Runtime.filterCondition[Index].matchType = filter->filterCondition[Index].matchType;
        WfpCopyValue(&Filter->Runtime.filterCondition[Index].conditionValue,
                     &filter->filterCondition[Index].conditionValue,
                     &Cursor);
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
    {
        Other = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
        if (IsEqualGUID(&Other->Key, &Filter->Key) && !(Other->State & WFP_STATE_DELETE_PENDING))
        {
            Status = STATUS_FWP_ALREADY_EXISTS;
            break;
        }
    }
    if (NT_SUCCESS(Status))
    {
        Filter->Runtime.filterId = ++WfpNextFilterId;
        if (filter->weight.type != FWP_UINT64)
        {
            Filter->Weight |= 0xFFFFFFFF - (UINT32)++WfpFilterSequence;
        }
        WfpInsertFilterLocked(Filter);
        if (id != NULL)
        {
            *id = Filter->Runtime.filterId;
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (!NT_SUCCESS(Status))
    {
        WfpDereferenceFilter(Filter);
    }
    return WfpEndOperation(Implicit, Status);
}

static
PWFP_FILTER
WfpFindFilterLocked(
    _In_opt_ const GUID *Key,
    _In_ UINT64 Id)
{
    PWFP_FILTER Filter;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
    {
        Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
        if (Filter->State & WFP_STATE_DELETE_PENDING)
        {
            continue;
        }
        if (Key != NULL ? IsEqualGUID(&Filter->Key, Key) : Filter->Runtime.filterId == Id)
        {
            return Filter;
        }
    }
    return NULL;
}

static
NTSTATUS
WfpDeleteFilter(
    _In_ HANDLE EngineHandle,
    _In_opt_ const GUID *Key,
    _In_ UINT64 Id)
{
    PWFP_SESSION Session;
    PWFP_FILTER Filter;
    BOOLEAN Implicit;
    NTSTATUS Status;
    KIRQL OldIrql;

    Status = WfpBeginOperation(EngineHandle, &Session, &Implicit);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Filter = WfpFindFilterLocked(Key, Id);
    if (Filter == NULL)
    {
        Status = STATUS_FWP_FILTER_NOT_FOUND;
    }
    else
    {
        Filter->State |= WFP_STATE_DELETE_PENDING;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    return WfpEndOperation(Implicit, Status);
}

NTSTATUS
NTAPI
FwpmFilterDeleteByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key)
{
    if (key == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    return WfpDeleteFilter(engineHandle, key, 0);
}

NTSTATUS
NTAPI
FwpmFilterDeleteById0(
    _In_ HANDLE engineHandle,
    _In_ UINT64 id)
{
    return WfpDeleteFilter(engineHandle, NULL, id);
}

NTSTATUS
WfpQueryFilterStats(
    _In_ UINT64 FilterId,
    _Out_ PWFP_IOCTL_FILTER_STATS Stats)
{
    PWFP_FILTER Filter;
    KIRQL OldIrql;

    RtlZeroMemory(Stats, sizeof(*Stats));
    WfpInitialize();

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Filter = WfpFindFilterLocked(NULL, FilterId);
    if (Filter != NULL)
    {
        Stats->FilterId = FilterId;
        Stats->LayerId = Filter->LayerId;
        Stats->Hits = (ULONG64)Filter->Hits;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    return (Filter != NULL) ? STATUS_SUCCESS : STATUS_FWP_FILTER_NOT_FOUND;
}

/* The bytes of the FWPM_FILTER0 copy of a filter, everything it points to included */
static
SIZE_T
WfpFilterOutSize(
    _In_ PWFP_FILTER Filter)
{
    SIZE_T Size, ValueSize;
    ULONG Index;

    Size = sizeof(FWPM_FILTER0) + sizeof(UINT64) + Filter->Runtime.numFilterConditions * sizeof(FWPM_FILTER_CONDITION0);
    for (Index = 0; Index < Filter->Runtime.numFilterConditions; Index++)
    {
        WfpValueSize(Filter->Runtime.filterCondition[Index].conditionValue.type,
                     &Filter->Runtime.filterCondition[Index].conditionValue,
                     &ValueSize);
        Size += ValueSize;
    }
    return ALIGN_UP_BY(Size, sizeof(UINT64)) + WfpMgmtOutSize(Filter->Mgmt);
}

/* Copy has WfpFilterOutSize(Filter) bytes, 8-aligned. Reads only nonpaged memory. */
static
VOID
WfpFilterOut(
    _In_ PWFP_FILTER Filter,
    _Out_ FWPM_FILTER0 *Copy)
{
    FWPM_FILTER_CONDITION0 *Conditions;
    PUCHAR Cursor;
    ULONG Index;

    RtlZeroMemory(Copy, WfpFilterOutSize(Filter));
    Copy->filterKey = Filter->Key;
    Copy->flags = Filter->Flags;
    Copy->layerKey = WfpLayers[Filter->LayerId].Key;
    Copy->subLayerKey = Filter->SubLayer->Key;
    Copy->weight.type = FWP_UINT64;
    Copy->weight.uint64 = (UINT64 *)(Copy + 1);
    *Copy->weight.uint64 = Filter->Weight;
    Copy->effectiveWeight = Copy->weight;
    Copy->numFilterConditions = Filter->Runtime.numFilterConditions;
    Conditions = (FWPM_FILTER_CONDITION0 *)(Copy->weight.uint64 + 1);
    Copy->filterCondition = Copy->numFilterConditions != 0 ? Conditions : NULL;
    Copy->action.type = Filter->Runtime.action.type;
    if (Filter->Callout != NULL)
    {
        Copy->action.calloutKey = Filter->Callout->Key;
    }
    Copy->rawContext = Filter->Runtime.context;
    Copy->filterId = Filter->Runtime.filterId;

    Cursor = (PUCHAR)(Conditions + Copy->numFilterConditions);
    for (Index = 0; Index < Copy->numFilterConditions; Index++)
    {
        Conditions[Index].fieldKey = WfpLayers[Filter->LayerId].Fields[Filter->Runtime.filterCondition[Index].fieldId];
        Conditions[Index].matchType = Filter->Runtime.filterCondition[Index].matchType;
        WfpCopyValue(&Conditions[Index].conditionValue,
                     &Filter->Runtime.filterCondition[Index].conditionValue,
                     &Cursor);
    }

    Cursor = (PUCHAR)ALIGN_UP_POINTER_BY(Cursor, sizeof(UINT64));
    WfpMgmtOut(Filter->Mgmt, &Copy->displayData, &Copy->providerKey, &Copy->providerData, &Cursor);
}

static
NTSTATUS
WfpGetFilter(
    _In_ HANDLE EngineHandle,
    _In_opt_ const GUID *Key,
    _In_ UINT64 Id,
    _Out_ FWPM_FILTER0 **Result)
{
    PWFP_FILTER Filter;
    FWPM_FILTER0 *Copy;
    KIRQL OldIrql;

    if (Result == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *Result = NULL;

    WfpInitialize();
    if (WfpFindSession(EngineHandle) == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Filter = WfpFindFilterLocked(Key, Id);
    if (Filter != NULL)
    {
        InterlockedIncrement(&Filter->References);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (Filter == NULL)
    {
        return STATUS_FWP_FILTER_NOT_FOUND;
    }

    Copy = ExAllocatePoolWithTag(NonPagedPoolNx, WfpFilterOutSize(Filter), WFP_TAG);
    if (Copy == NULL)
    {
        WfpDereferenceFilter(Filter);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    WfpFilterOut(Filter, Copy);

    WfpDereferenceFilter(Filter);
    *Result = Copy;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
FwpmFilterGetByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key,
    _Out_ FWPM_FILTER0 **filter)
{
    if (key == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    return WfpGetFilter(engineHandle, key, 0, filter);
}

NTSTATUS
NTAPI
FwpmFilterGetById0(
    _In_ HANDLE engineHandle,
    _In_ UINT64 id,
    _Out_ FWPM_FILTER0 **filter)
{
    return WfpGetFilter(engineHandle, NULL, id, filter);
}

VOID
NTAPI
FwpmFreeMemory0(
    _Inout_ PVOID *p)
{
    if (p != NULL && *p != NULL)
    {
        ExFreePoolWithTag(*p, WFP_TAG);
        *p = NULL;
    }
}

static
NTSTATUS
WfpRegisterCallout(
    _In_ const GUID *Key,
    _In_ UINT32 Flags,
    _In_ UCHAR Version,
    _In_opt_ PVOID ClassifyFn,
    _In_opt_ FWPS_CALLOUT_NOTIFY_FN0 NotifyFn,
    _In_opt_ FWPS_CALLOUT_FLOW_DELETE_NOTIFY_FN0 FlowDeleteFn,
    _Out_opt_ UINT32 *CalloutId)
{
    PWFP_FILTER Filter, Existing = NULL, Next;
    PWFP_CALLOUT Callout, New;
    PLIST_ENTRY Entry;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    WfpInitialize();
    if (WfpNblPool == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    New = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*New), WFP_TAG);
    if (New == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(New, sizeof(*New));
    New->Key = *Key;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Callout = WfpFindCalloutByKeyLocked(Key);
    if (Callout != NULL && Callout->Registered)
    {
        Status = STATUS_FWP_ALREADY_EXISTS;
    }
    else
    {
        if (Callout == NULL)
        {
            Callout = New;
            New = NULL;
            Callout->Id = ++WfpNextCalloutId;
            InsertTailList(&WfpCallouts, &Callout->Link);
        }
        Callout->References++;
        Callout->Flags = Flags;
        Callout->Version = Version;
        Callout->ClassifyFn = ClassifyFn;
        Callout->NotifyFn = NotifyFn;
        Callout->FlowDeleteFn = FlowDeleteFn;
        Callout->Registered = TRUE;
        if (CalloutId != NULL)
        {
            *CalloutId = Callout->Id;
        }

        for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
        {
            Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
            if (Filter->Callout == Callout && Filter->State == 0)
            {
                InterlockedIncrement(&Filter->References);
                Filter->Next = Existing;
                Existing = Filter;
            }
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (New != NULL)
    {
        ExFreePoolWithTag(New, WFP_TAG);
    }

    for (Filter = Existing; Filter != NULL; Filter = Next)
    {
        Next = Filter->Next;
        WfpNotifyFilter(Filter, FWPS_CALLOUT_NOTIFY_ADD_FILTER, NULL);
        WfpDereferenceFilter(Filter);
    }
    return Status;
}

NTSTATUS
NTAPI
FwpsCalloutRegister0(
    _Inout_ void *deviceObject,
    _In_ const FWPS_CALLOUT0 *callout,
    _Out_opt_ UINT32 *calloutId)
{
    if (deviceObject == NULL || callout == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    return WfpRegisterCallout(&callout->calloutKey,
                              callout->flags,
                              0,
                              callout->classifyFn,
                              callout->notifyFn,
                              callout->flowDeleteFn,
                              calloutId);
}

static
NTSTATUS
WfpRegisterCallout3(
    _Inout_ void *DeviceObject,
    _In_ const FWPS_CALLOUT3 *Callout,
    _In_ UCHAR Version,
    _Out_opt_ UINT32 *CalloutId)
{
    if (DeviceObject == NULL || Callout == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    return WfpRegisterCallout(&Callout->calloutKey,
                              Callout->flags,
                              Version,
                              Callout->classifyFn,
                              (FWPS_CALLOUT_NOTIFY_FN0)Callout->notifyFn,
                              Callout->flowDeleteFn,
                              CalloutId);
}

NTSTATUS
NTAPI
FwpsCalloutRegister1(
    _Inout_ void *deviceObject,
    _In_ const FWPS_CALLOUT1 *callout,
    _Out_opt_ UINT32 *calloutId)
{
    return WfpRegisterCallout3(deviceObject, (const FWPS_CALLOUT3 *)callout, 1, calloutId);
}

NTSTATUS
NTAPI
FwpsCalloutRegister2(
    _Inout_ void *deviceObject,
    _In_ const FWPS_CALLOUT2 *callout,
    _Out_opt_ UINT32 *calloutId)
{
    return WfpRegisterCallout3(deviceObject, (const FWPS_CALLOUT3 *)callout, 2, calloutId);
}

NTSTATUS
NTAPI
FwpsCalloutRegister3(
    _Inout_ void *deviceObject,
    _In_ const FWPS_CALLOUT3 *callout,
    _Out_opt_ UINT32 *calloutId)
{
    return WfpRegisterCallout3(deviceObject, callout, 3, calloutId);
}

static
NTSTATUS
WfpUnregisterCallout(
    _In_opt_ const GUID *Key,
    _In_ UINT32 Id)
{
    PWFP_CALLOUT Callout;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Callout = Key != NULL ? WfpFindCalloutByKeyLocked(Key) : WfpFindCalloutById(Id);
    if (Callout == NULL || !Callout->Registered)
    {
        Status = STATUS_FWP_CALLOUT_NOT_FOUND;
    }
    else if (Callout->FlowContexts != 0)
    {
        Status = STATUS_DEVICE_BUSY;
    }
    else
    {
        Callout->Registered = FALSE;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    WfpWaitForCallout(Callout);
    /* Its pended classifies fail closed now, a completion from the unloading driver being a no-op.
       An operation it pended still waits for its completion (as on Windows 11 26100). */
    WfpPendCancelCallout(Callout->Id);
    WfpDereferenceCallout(Callout);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
FwpsCalloutUnregisterById0(
    _In_ const UINT32 calloutId)
{
    return WfpUnregisterCallout(NULL, calloutId);
}

NTSTATUS
NTAPI
FwpsCalloutUnregisterByKey0(
    _In_ const GUID *calloutKey)
{
    if (calloutKey == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    return WfpUnregisterCallout(calloutKey, 0);
}

static
BOOLEAN
WfpNumber(
    _In_ FWP_DATA_TYPE Type,
    _In_ const FWP_CONDITION_VALUE0 *Value,
    _Out_ PUINT64 Number)
{
    switch (Type)
    {
        case FWP_UINT8:
            *Number = Value->uint8;
            return TRUE;

        case FWP_UINT16:
            *Number = Value->uint16;
            return TRUE;

        case FWP_UINT32:
            *Number = Value->uint32;
            return TRUE;

        case FWP_UINT64:
            *Number = *Value->uint64;
            return TRUE;

        default:
            return FALSE;
    }
}

static
SIZE_T
WfpBytes(
    _In_ FWP_DATA_TYPE Type,
    _In_ const FWP_CONDITION_VALUE0 *Value,
    _Out_ const UCHAR **Bytes)
{
    switch (Type)
    {
        case FWP_BYTE_ARRAY16_TYPE:
            *Bytes = Value->byteArray16->byteArray16;
            return sizeof(FWP_BYTE_ARRAY16);

        case FWP_BYTE_ARRAY6_TYPE:
            *Bytes = Value->byteArray6->byteArray6;
            return sizeof(FWP_BYTE_ARRAY6);

        case FWP_BYTE_BLOB_TYPE:
        case FWP_SECURITY_DESCRIPTOR_TYPE:
        case FWP_TOKEN_ACCESS_INFORMATION_TYPE:
            *Bytes = Value->byteBlob->data;
            return Value->byteBlob->size;

        case FWP_SID:
            *Bytes = (const UCHAR *)Value->sid;
            return RtlLengthSid(Value->sid);

        case FWP_UNICODE_STRING_TYPE:
            *Bytes = (const UCHAR *)Value->unicodeString;
            return wcslen(Value->unicodeString) * sizeof(WCHAR);

        default:
            *Bytes = NULL;
            return 0;
    }
}

static
BOOLEAN
WfpCompare(
    _In_ const FWP_CONDITION_VALUE0 *Condition,
    _In_ const FWP_VALUE0 *Value,
    _Out_ PLONG Result)
{
    const FWP_CONDITION_VALUE0 *Incoming = (const FWP_CONDITION_VALUE0 *)Value;
    const UCHAR *Left, *Right;
    UINT64 A, B;
    SIZE_T LeftSize, RightSize, Index;

    if (WfpNumber(Value->type, Incoming, &A) && WfpNumber(Condition->type, Condition, &B))
    {
        *Result = A < B ? -1 : (A > B ? 1 : 0);
        return TRUE;
    }

    if (Value->type != Condition->type || Value->uint64 == NULL)
    {
        return FALSE;
    }

    LeftSize = WfpBytes(Value->type, Incoming, &Left);
    RightSize = WfpBytes(Condition->type, Condition, &Right);
    if (Left == NULL || Right == NULL)
    {
        return FALSE;
    }

    for (Index = 0; Index < min(LeftSize, RightSize); Index++)
    {
        if (Left[Index] != Right[Index])
        {
            *Result = Left[Index] < Right[Index] ? -1 : 1;
            return TRUE;
        }
    }
    *Result = LeftSize < RightSize ? -1 : (LeftSize > RightSize ? 1 : 0);
    return TRUE;
}

/* How a filter is matched. Phase 1 runs under WfpLock at DISPATCH_LEVEL and cannot make an
   access check: a user condition is only noted there (Deferred) and the filter decided again
   in phase 2, at the caller's IRQL with the lock dropped (CheckAccess). Failed records a user
   condition that could not be evaluated, which is a classify failure (D-FAIL). */
typedef struct _WFP_MATCH_STATE
{
    BOOLEAN CheckAccess;
    BOOLEAN Deferred;
    BOOLEAN Failed;
    BOOLEAN UserField;      /* the condition being matched is on ALE_USER_ID */
} WFP_MATCH_STATE, *PWFP_MATCH_STATE;

static
BOOLEAN
WfpMatchCondition(
    _In_ const FWPS_FILTER_CONDITION0 *Condition,
    _In_ const FWP_VALUE0 *Value,
    _Inout_ PWFP_MATCH_STATE State)
{
    BOOLEAN Granted;
    const FWP_CONDITION_VALUE0 *Incoming = (const FWP_CONDITION_VALUE0 *)Value;
    const FWP_V6_ADDR_AND_MASK *Mask6;
    LONG Result, High;
    UINT64 A, B;
    ULONG Index;
    BOOLEAN Equal;

    switch (Condition->matchType)
    {
        case FWP_MATCH_EQUAL:
        case FWP_MATCH_EQUAL_CASE_INSENSITIVE:
        case FWP_MATCH_NOT_EQUAL:
            if (Condition->conditionValue.type == FWP_SECURITY_DESCRIPTOR_TYPE)
            {
                /* ALE_REMOTE_USER_ID and ALE_REMOTE_MACHINE_ID are not supplied: no value, no
                   match. ALE_USER_ID is supplied for every ALE classification, so its absence
                   means the identity could not be captured, which fails the classification. */
                if (Value->type == FWP_EMPTY && !State->UserField)
                {
                    return FALSE;
                }
                /* ALE_USER_ID: an access check of the classified user against the descriptor */
                if (!State->CheckAccess)
                {
                    State->Deferred = TRUE;
                    return TRUE;
                }
                if (Value->type != FWP_TOKEN_ACCESS_INFORMATION_TYPE || Value->tokenAccessInformation == NULL ||
                    !NT_SUCCESS(WfpCheckUserAccess(Value->tokenAccessInformation, Condition->conditionValue.sd,
                                                   &Granted)))
                {
                    State->Failed = TRUE;
                    return FALSE;
                }
                Equal = Granted;
            }
            else if (Condition->conditionValue.type == FWP_V4_ADDR_MASK && Value->type == FWP_UINT32)
            {
                Equal = ((Value->uint32 ^ Condition->conditionValue.v4AddrMask->addr) &
                         Condition->conditionValue.v4AddrMask->mask) == 0;
            }
            else if (Condition->conditionValue.type == FWP_V6_ADDR_MASK && Value->type == FWP_BYTE_ARRAY16_TYPE)
            {
                Mask6 = Condition->conditionValue.v6AddrMask;
                Equal = Mask6->prefixLength <= 128;
                for (Index = 0; Equal && Index < Mask6->prefixLength; Index++)
                {
                    if ((Value->byteArray16->byteArray16[Index / 8] ^ Mask6->addr[Index / 8]) & (0x80 >> (Index % 8)))
                    {
                        Equal = FALSE;
                    }
                }
            }
            else if (WfpCompare(&Condition->conditionValue, Value, &Result))
            {
                Equal = (Result == 0);
            }
            else
            {
                return FALSE;
            }
            return Condition->matchType == FWP_MATCH_NOT_EQUAL ? !Equal : Equal;

        case FWP_MATCH_GREATER:
            return WfpCompare(&Condition->conditionValue, Value, &Result) && Result > 0;

        case FWP_MATCH_LESS:
            return WfpCompare(&Condition->conditionValue, Value, &Result) && Result < 0;

        case FWP_MATCH_GREATER_OR_EQUAL:
            return WfpCompare(&Condition->conditionValue, Value, &Result) && Result >= 0;

        case FWP_MATCH_LESS_OR_EQUAL:
            return WfpCompare(&Condition->conditionValue, Value, &Result) && Result <= 0;

        case FWP_MATCH_RANGE:
            if (Condition->conditionValue.type != FWP_RANGE_TYPE)
            {
                return FALSE;
            }
            return WfpCompare((const FWP_CONDITION_VALUE0 *)&Condition->conditionValue.rangeValue->valueLow, Value, &Result) &&
                   WfpCompare((const FWP_CONDITION_VALUE0 *)&Condition->conditionValue.rangeValue->valueHigh, Value, &High) &&
                   Result >= 0 && High <= 0;

        case FWP_MATCH_FLAGS_ALL_SET:
        case FWP_MATCH_FLAGS_ANY_SET:
        case FWP_MATCH_FLAGS_NONE_SET:
            if (!WfpNumber(Value->type, Incoming, &A) ||
                !WfpNumber(Condition->conditionValue.type, &Condition->conditionValue, &B))
            {
                return FALSE;
            }
            if (Condition->matchType == FWP_MATCH_FLAGS_ALL_SET)
            {
                return (A & B) == B;
            }
            return Condition->matchType == FWP_MATCH_FLAGS_ANY_SET ? (A & B) != 0 : (A & B) == 0;

        default:
            return FALSE;
    }
}

static
BOOLEAN
WfpMatchFilter(
    _In_ PWFP_FILTER Filter,
    _In_reads_(ValueCount) const FWPS_INCOMING_VALUE0 *Values,
    _In_ ULONG ValueCount,
    _Inout_ PWFP_MATCH_STATE State)
{
    const FWPS_FILTER_CONDITION0 *Conditions = Filter->Runtime.filterCondition;
    ULONG Count = Filter->Runtime.numFilterConditions;
    ULONG Index, Other;
    BOOLEAN Matched;

    for (Index = 0; Index < Count; Index++)
    {
        for (Other = 0; Other < Index; Other++)
        {
            if (Conditions[Other].fieldId == Conditions[Index].fieldId)
            {
                break;
            }
        }
        if (Other != Index)
        {
            continue;
        }
        if (Conditions[Index].fieldId >= ValueCount)
        {
            return FALSE;
        }

        Matched = FALSE;
        for (Other = Index; !Matched && Other < Count; Other++)
        {
            if (Conditions[Other].fieldId == Conditions[Index].fieldId)
            {
                State->UserField = IsEqualGUID(&WfpLayers[Filter->LayerId].Fields[Conditions[Index].fieldId],
                                               &WfpConditionAleUserId);
                Matched = WfpMatchCondition(&Conditions[Other], &Values[Conditions[Index].fieldId].value, State);
            }
        }
        if (!Matched)
        {
            return FALSE;
        }
    }
    return TRUE;
}

/* Release the per-call pins taken for a callout invocation (the filter reference is
 * dropped separately, in the classify cleanup, for every collected filter). */
static
VOID
WfpReleaseCalloutContext(
    _In_ PWFP_CALLOUT Callout,
    _In_opt_ PWFP_FLOW_CONTEXT FlowContext)
{
    BOOLEAN Delete = FALSE;
    KIRQL OldIrql;

    InterlockedDecrement(&Callout->Active);
    if (FlowContext != NULL)
    {
        KeAcquireSpinLock(&WfpLock, &OldIrql);
        Delete = (--FlowContext->Active == 0 && FlowContext->Removed);
        KeReleaseSpinLock(&WfpLock, OldIrql);
        if (Delete)
        {
            WfpDeleteFlowContext(FlowContext);
        }
    }
}

/* ALE authorization layers: a classification failure here (e.g. match overflow) fails
 * closed in mode On (D-FAIL). The UDP first-packet path classifies at AUTH_CONNECT /
 * AUTH_RECV_ACCEPT, so it is covered. Inspection layers (STREAM, DATAGRAM_DATA, packet)
 * are not listed: a failure there is permit + event. FLOW_ESTABLISHED authorizes the
 * flow (D-FLOWBLOCK), so it is treated as an authorization layer too. */
static
BOOLEAN
WfpLayerIsAuthorizing(
    _In_ UINT16 LayerId)
{
    switch (LayerId)
    {
        case FWPS_LAYER_ALE_RESOURCE_ASSIGNMENT_V4:
        case FWPS_LAYER_ALE_RESOURCE_ASSIGNMENT_V6:
        case FWPS_LAYER_ALE_AUTH_LISTEN_V4:
        case FWPS_LAYER_ALE_AUTH_LISTEN_V6:
        case FWPS_LAYER_ALE_AUTH_CONNECT_V4:
        case FWPS_LAYER_ALE_AUTH_CONNECT_V6:
        case FWPS_LAYER_ALE_AUTH_RECV_ACCEPT_V4:
        case FWPS_LAYER_ALE_AUTH_RECV_ACCEPT_V6:
        case FWPS_LAYER_ALE_FLOW_ESTABLISHED_V4:
        case FWPS_LAYER_ALE_FLOW_ESTABLISHED_V6:
            return TRUE;
        default:
            return FALSE;
    }
}

/* Firewall policy = the Windows Firewall sublayer; verdicts of every other filter, kernel callouts
 * included, are enforced in either mode. */
static const GUID WfpPolicySubLayer =
    { 0xb3cdd441, 0xaf90, 0x41ba, { 0xa7, 0x45, 0x7c, 0x60, 0x08, 0xff, 0x23, 0x01 } };

static
BOOLEAN
WfpFilterIsPolicy(
    _In_ PWFP_FILTER Filter)
{
    return Filter->SubLayer != NULL && IsEqualGUID(&Filter->SubLayer->Key, &WfpPolicySubLayer);
}

/* The filter a classification sees by this id: committed, even if a transaction that is still
   open deletes it (as the filter walk sees it), and not one that is only added by one */
static
PWFP_FILTER
WfpFindClassifyFilterLocked(
    _In_ UINT64 Id)
{
    PWFP_FILTER Filter;
    PLIST_ENTRY Entry;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
    {
        Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
        if (!(Filter->State & WFP_STATE_UNCOMMITTED) && Filter->Runtime.filterId == Id)
        {
            return Filter;
        }
    }
    return NULL;
}

/* The BLOCK to carry when the operation pends again under the BLOCK of filter NewId: the one
   that stood when it last pended if only that one is enforced, or if both are and it comes
   later in the walk, where fewer PERMITs can lift it */
static
UINT64
WfpStandingBlockToCarry(
    _In_ const WFP_CLASSIFY_CONTEXT *Context,
    _In_ UINT64 NewId,
    _In_ BOOLEAN NewEnforced,
    _In_ BOOLEAN Enforcing)
{
    PWFP_FILTER Previous, New;
    UINT64 Carry = NewId;
    KIRQL OldIrql;

    if (Context->Resume == NULL || Context->Resume->StandingBlock == 0)
    {
        return NewId;
    }
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Previous = WfpFindClassifyFilterLocked(Context->Resume->StandingBlock);
    New = WfpFindClassifyFilterLocked(NewId);
    if (Previous != NULL && (Enforcing || !WfpFilterIsPolicy(Previous)) &&
        (!NewEnforced || New == NULL || WfpFilterPrecedes(New, Previous)))
    {
        Carry = Context->Resume->StandingBlock;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return Carry;
}

VOID
WfpClassify(
    _In_ UINT16 LayerId,
    _In_reads_(ValueCount) FWPS_INCOMING_VALUE0 *Values,
    _In_ ULONG ValueCount,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _In_ UINT64 FlowId,
    _In_opt_ PWFP_LAYER_DATA_ROUTINE LayerDataRoutine,
    _In_opt_ PVOID LayerDataContext,
    _Out_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    WfpClassifyEx(LayerId, Values, ValueCount, Metadata, FlowId, LayerDataRoutine, LayerDataContext, NULL, ClassifyOut);
}

VOID
WfpClassifyEx(
    _In_ UINT16 LayerId,
    _In_reads_(ValueCount) FWPS_INCOMING_VALUE0 *Values,
    _In_ ULONG ValueCount,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _In_ UINT64 FlowId,
    _In_opt_ PWFP_LAYER_DATA_ROUTINE LayerDataRoutine,
    _In_opt_ PVOID LayerDataContext,
    _Inout_opt_ PWFP_CLASSIFY_CONTEXT Context,
    _Out_ FWPS_CLASSIFY_OUT0 *ClassifyOut)
{
    PWFP_FILTER Matches[WFP_MATCH_STACK];   /* filter pointers only: 64 * sizeof(ptr) = 512B x64 / 256B i386 */
    ULONG64 DeferredMask = 0;               /* Matches[] entries whose user condition is still open */
    C_ASSERT(WFP_MATCH_STACK <= 64);
    WFP_MATCH_STATE MatchState;
    BOOLEAN AccessFailure = FALSE;
    FWP_ACTION_TYPE FilterAction;
    ULONG Kept;
    BOOLEAN Suppressed;
    FWPS_INCOMING_VALUES0 Incoming;
    PWFP_SUBLAYER SubLayer = NULL;
    PWFP_CALLOUT Callout;
    PWFP_FILTER Filter;
    PWFP_FLOW_CONTEXT FlowContext;
    PLIST_ENTRY Entry;
    PVOID LayerData = NULL;
    BOOLEAN Decided = FALSE, HaveData = FALSE, Overflow = FALSE, Pended = FALSE;
    FWP_ACTION_TYPE Action = FWP_ACTION_PERMIT, Before;
    UINT32 Rights = FWPS_RIGHT_ACTION_WRITE, RightsBefore;
    UINT64 FlowValue;
    ULONG Count = 0, Index, Dropped = 0;
    ULONG Stored, StoredUsed = 0;
    BOOLEAN StoredFilterExists, CalloutPended, BlockEnforced;
    UINT64 HardBlockId = 0;   /* a BLOCK of a filter outside the firewall policy stands: its filter */
    UINT64 LastHardBlockId = 0;   /* the last such BLOCK of the walk, while one stands */
    UINT64 FilterIdBefore = 0;
    PWFP_FILTER PermitFilter = NULL;   /* the last filter that permitted explicitly */
    PWFP_FILTER Resume = NULL;         /* referenced: the next collection round starts after it */
    BOOLEAN Rescan = FALSE, Pinned = FALSE;
    KIRQL OldIrql, EntryIrql = KeGetCurrentIrql();

    RtlZeroMemory(ClassifyOut, sizeof(*ClassifyOut));
    ClassifyOut->actionType = FWP_ACTION_PERMIT;
    ClassifyOut->rights = FWPS_RIGHT_ACTION_WRITE;
    if (LayerId >= WFP_MAX_LAYERS || WfpLayerFilters[LayerId] == 0)
    {
        return;
    }

    /* Phase 1 (lock held): collect matching filter pointers, reference each so it
     * survives into phase 2, and count hits. The scan is NOT capped; a filter beyond the
     * stack window is counted and flagged (Overflow), never silently skipped.
     * A filter with a user condition takes a slot until the access check below decides
     * it. When the window overflowed and the check freed slots, collection runs again
     * from the filter after the last one collected, until nothing overflows or no slot
     * is freed. From its first round to its last the classification holds a pin, and a
     * commit waits until no pin is held: every round sees the same committed filters. */
    if (EntryIrql < DISPATCH_LEVEL)
    {
        KeEnterCriticalRegion();   /* no suspend while the pin is held */
    }
    for (;;)
    {
        KeAcquireSpinLock(&WfpLock, &OldIrql);
        while (!Rescan && WfpCommitsWaiting != 0 && EntryIrql == PASSIVE_LEVEL)
        {
            /* A commit waits for the pins to go: take none before it is done */
            KeReleaseSpinLock(&WfpLock, OldIrql);
            WfpDelay();
            KeAcquireSpinLock(&WfpLock, &OldIrql);
        }
        if (Resume != NULL && IsListEmpty(&Resume->Link))
        {
            KeReleaseSpinLock(&WfpLock, OldIrql);
            WfpDereferenceFilter(Resume);
            Resume = NULL;
            break;
        }
        Overflow = FALSE;
        Dropped = 0;
        for (Entry = Resume != NULL ? Resume->Link.Flink : WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
        {
            Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
            RtlZeroMemory(&MatchState, sizeof(MatchState));
            if (Filter->LayerId != LayerId || (Filter->State & WFP_STATE_UNCOMMITTED) ||
                (Filter->Flags & FWPM_FILTER_FLAG_DISABLED) || !WfpMatchFilter(Filter, Values, ValueCount, &MatchState))
            {
                continue;
            }

            if (!MatchState.Deferred && !Rescan)
            {
                InterlockedIncrement64(&Filter->Hits);   /* per-filter hit counter, once */
            }
            if (Count >= WFP_MATCH_STACK)
            {
                Overflow = TRUE;
                Dropped++;
                continue;
            }
            InterlockedIncrement(&Filter->References);
            if (MatchState.Deferred)
            {
                DeferredMask |= 1ULL << Count;
            }
            Matches[Count++] = Filter;
        }
        if (Resume != NULL)
        {
            WfpDereferenceFilter(Resume);   /* still linked, so not the last reference */
            Resume = NULL;
        }
        if (Overflow && DeferredMask != 0)
        {
            /* Where the next round starts, if the access check frees a slot */
            Resume = Matches[Count - 1];
            InterlockedIncrement(&Resume->References);
            if (!Pinned)
            {
                Pinned = TRUE;
                WfpCollectPins++;
            }
        }
        KeReleaseSpinLock(&WfpLock, OldIrql);

        /* Filters with a user condition, decided now that an access check can run. Above
           PASSIVE_LEVEL it cannot: the filter is dropped and the classification failed. */
        if (DeferredMask != 0)
        {
            for (Index = 0, Kept = 0; Index < Count; Index++)
            {
                if (DeferredMask & (1ULL << Index))
                {
                    RtlZeroMemory(&MatchState, sizeof(MatchState));
                    MatchState.CheckAccess = TRUE;
                    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
                    {
                        MatchState.Failed = TRUE;
                    }
                    else if (WfpMatchFilter(Matches[Index], Values, ValueCount, &MatchState) && !MatchState.Failed)
                    {
                        InterlockedIncrement64(&Matches[Index]->Hits);
                        Matches[Kept++] = Matches[Index];
                        continue;
                    }
                    AccessFailure |= MatchState.Failed;
                    WfpDereferenceFilter(Matches[Index]);
                    continue;
                }
                Matches[Kept++] = Matches[Index];
            }
            Count = Kept;
            DeferredMask = 0;
        }
        if (Resume == NULL)
        {
            break;
        }
        if (Count == WFP_MATCH_STACK)
        {
            /* No slot freed: the overflow stands. A failed access check frees its slot as well:
               the filters after the window may still hold a BLOCK enforced in either mode */
            WfpDereferenceFilter(Resume);
            Resume = NULL;
            break;
        }
        Rescan = TRUE;
    }
    if (Pinned)
    {
        KeAcquireSpinLock(&WfpLock, &OldIrql);
        WfpCollectPins--;
        KeReleaseSpinLock(&WfpLock, OldIrql);
    }
    if (EntryIrql < DISPATCH_LEVEL)
    {
        KeLeaveCriticalRegion();
    }

    Incoming.layerId = LayerId;
    Incoming.valueCount = ValueCount;
    Incoming.incomingValue = Values;

    /* Phase 2 (lock released): decide per sublayer, stopping at the first decisive filter.
     * A callout filter needs its flow context looked up and pinned under the lock, so we
     * re-acquire briefly for that one filter, then call the callout with the lock released
     * (unchanged callout semantics). */
    for (Index = 0; Index < Count; Index++)
    {
        Filter = Matches[Index];
        if (Filter->SubLayer != SubLayer)
        {
            SubLayer = Filter->SubLayer;
            Decided = FALSE;
        }
        if (Decided)
        {
            continue;
        }

        Callout = Filter->Callout;
        if (Callout == NULL || !Callout->Registered || Callout->ClassifyFn == NULL)
        {
CalloutUnavailable:
            Before = Filter->Runtime.action.type;
            if (Callout != NULL)
            {
                if (Before == FWP_ACTION_CALLOUT_INSPECTION)
                {
                    continue;
                }
                Before = (Filter->Flags & FWPM_FILTER_FLAG_PERMIT_IF_CALLOUT_UNREGISTERED) ? FWP_ACTION_PERMIT : FWP_ACTION_BLOCK;
            }

            if (Before == FWP_ACTION_BLOCK)
            {
                Action = FWP_ACTION_BLOCK;
                Rights &= ~FWPS_RIGHT_ACTION_WRITE;
                ClassifyOut->filterId = Filter->Runtime.filterId;
                if (!WfpFilterIsPolicy(Filter))
                {
                    LastHardBlockId = Filter->Runtime.filterId;
                    if (HardBlockId == 0)
                    {
                        HardBlockId = Filter->Runtime.filterId;
                    }
                }
            }
            else if (Rights & FWPS_RIGHT_ACTION_WRITE)
            {
                Action = FWP_ACTION_PERMIT;
                PermitFilter = Filter;
                HardBlockId = 0;
                LastHardBlockId = 0;
                ClassifyOut->filterId = Filter->Runtime.filterId;
                if (Filter->Runtime.flags & FWPS_FILTER_FLAG_CLEAR_ACTION_RIGHT)
                {
                    Rights &= ~FWPS_RIGHT_ACTION_WRITE;
                }
            }
            Decided = TRUE;
            continue;
        }

        if (Context != NULL && Context->Resume != NULL)
        {
            for (Stored = 0; Stored < Context->Resume->Count; Stored++)
            {
                if (!(StoredUsed & (1UL << Stored)) &&
                    Context->Resume->Verdicts[Stored].FilterId == Filter->Runtime.filterId &&
                    Context->Resume->Verdicts[Stored].CalloutId == Callout->Id)
                {
                    break;
                }
            }
            if (Stored < Context->Resume->Count)
            {
                /* Classifying again after this callout completed a pended classification: its
                   verdict stands in for calling it, once, and is arbitrated like any other */
                StoredUsed |= 1UL << Stored;
                Before = Action;
                RightsBefore = Rights;
                ClassifyOut->actionType = Context->Resume->Verdicts[Stored].Action;
                ClassifyOut->rights = Context->Resume->Verdicts[Stored].Rights & Rights;
                goto Arbitrate;
            }
        }

        KeAcquireSpinLock(&WfpLock, &OldIrql);
        if (!Callout->Registered || Callout->ClassifyFn == NULL)
        {
            KeReleaseSpinLock(&WfpLock, OldIrql);
            goto CalloutUnavailable;
        }
        FlowContext = WfpFindFlowContextLocked(FlowId, LayerId, Callout);
        if (FlowContext == NULL && (Callout->Flags & FWP_CALLOUT_FLAG_CONDITIONAL_ON_FLOW))
        {
            KeReleaseSpinLock(&WfpLock, OldIrql);
            continue;
        }
        FlowValue = 0;
        if (FlowContext != NULL)
        {
            FlowContext->Active++;
            FlowValue = FlowContext->Context;
        }
        InterlockedIncrement(&Callout->Active);
        KeReleaseSpinLock(&WfpLock, OldIrql);

        if (!HaveData && LayerDataRoutine != NULL)
        {
            LayerData = LayerDataRoutine(LayerDataContext);
            HaveData = TRUE;
        }

        Before = Action;
        RightsBefore = Rights;
        FilterIdBefore = ClassifyOut->filterId;
        ClassifyOut->actionType = 0;
        ClassifyOut->rights = Rights;
        if (Context != NULL)
        {
            Context->Key.CalloutId = Callout->Id;
            Context->Key.FilterId = Filter->Runtime.filterId;
        }
        if (Callout->Version == 0)
        {
            ((FWPS_CALLOUT_CLASSIFY_FN0)Callout->ClassifyFn)(&Incoming,
                                                             Metadata,
                                                             LayerData,
                                                             &Filter->Runtime,
                                                             FlowValue,
                                                             ClassifyOut);
        }
        else
        {
            /* Windows 11 26100 passes a classify context at the connect and bind redirect layers
               and NULL at the ALE authorization layers, where the context is reached through
               completionHandle */
            ((FWPS_CALLOUT_CLASSIFY_FN3)Callout->ClassifyFn)(&Incoming,
                                                             Metadata,
                                                             LayerData,
                                                             (LayerId == FWPS_LAYER_ALE_CONNECT_REDIRECT_V4 ||
                                                              LayerId == FWPS_LAYER_ALE_BIND_REDIRECT_V4) ?
                                                             (PVOID)Context : NULL,
                                                             (const FWPS_FILTER3 *)&Filter->Runtime,
                                                             FlowValue,
                                                             ClassifyOut);
        }

        WfpReleaseCalloutContext(Callout, FlowContext);

#ifdef WFP_TEST_HOOKS
        if (Context != NULL && Context->Handle != 0 && !Pended &&
            InterlockedCompareExchange(&WfpTestCancelAfterCallout, 0, 1) == 1)
        {
            /* The endpoint closes between the callout's return and the engine's read */
            WfpPendCancelEndpoint(Context->Key.EndpointId);
        }
#endif

        /* Once an operation pended, its handle stays in the context (a callout below may only
           add its own pend to it) but belongs to the callout that pended it */
        if (Context != NULL && Context->Handle != 0 && !Pended)
        {
            /* An operation handle exists only once pended; its entry may already be gone (endpoint
               closed), which must still read as pended so that the connect fails closed */
            CalloutPended = Context->PendKind == WFP_PEND_KIND_OPERATION ||
                            WfpPendSealUnlessPended(Context->Handle);
            if (CalloutPended && Before == FWP_ACTION_BLOCK &&
                (!(RightsBefore & FWPS_RIGHT_ACTION_WRITE) ||
                 Filter->Runtime.action.type == FWP_ACTION_CALLOUT_INSPECTION))
            {
                /* A BLOCK this callout cannot override (it may not, or it only inspects) is
                   decided: what it completes with cannot change the outcome. If that BLOCK is
                   enforced (mode On, or a filter outside the firewall policy), the engine gives
                   up the context and the BLOCK stands, still attributed to its own filter. A
                   firewall policy BLOCK in mode Off is only reported, so the callout's verdict
                   matters: it pends as usual, and the BLOCK goes along as a standing one. */
                BlockEnforced = WfpModeEnforcing() || HardBlockId != 0;
                /* At the redirect layers no verdict is decided: the pend holds the connect or the
                   bind whatever the BLOCK above it (as on Windows 11 26100) */
                if (BlockEnforced && LayerId != FWPS_LAYER_ALE_CONNECT_REDIRECT_V4 &&
                    LayerId != FWPS_LAYER_ALE_BIND_REDIRECT_V4)
                {
                    WfpPendDrop(Context->Handle);
                    Context->Handle = 0;
                    ClassifyOut->filterId = FilterIdBefore;
                    ClassifyOut->flags &= ~FWPS_CLASSIFY_OUT_FLAG_ABSORB;
                    continue;
                }
            }
            if (CalloutPended)
            {
                /* A BLOCK in place goes with the context, for a reauthorization that its filter may
                   not match, unless the one carried from the last pend is the stronger one */
                if (Before != FWP_ACTION_BLOCK)
                {
                    Context->StandingBlock = 0;
                }
                else
                {
                    BOOLEAN Enforcing = WfpModeEnforcing();

                    /* The last enforced BLOCK so far: the last in mode On, else the last of no policy */
                    Context->StandingBlock =
                        WfpStandingBlockToCarry(Context,
                                                (Enforcing || LastHardBlockId == 0) ? FilterIdBefore : LastHardBlockId,
                                                HardBlockId != 0 || Enforcing, Enforcing);
                }
                /* The callout pended its verdict: the operation is absorbed until it completes, and
                   is then classified again with that verdict in place of this call. After a
                   completed classify that classification has the flags of this one, and the walk
                   stops here; after FwpsCompleteOperation0 it is a reauthorization, and the
                   sublayers below are still called now, unable to change the outcome. */
                Pended = TRUE;
                Action = FWP_ACTION_BLOCK;
                Rights &= ~FWPS_RIGHT_ACTION_WRITE;
                ClassifyOut->filterId = Filter->Runtime.filterId;
                if (Context->PendKind == WFP_PEND_KIND_OPERATION)
                {
                    Decided = TRUE;
                    continue;
                }
                break;
            }
            /* Acquired and not pended (and now sealed, in the same step, so a worker cannot pend
               it in between): the handle is the callout's own business, and the next callout of
               this classification may acquire one */
            Context->Handle = 0;
        }

Arbitrate:
        if (Filter->Runtime.action.type == FWP_ACTION_CALLOUT_INSPECTION)
        {
            continue;
        }

        if (ClassifyOut->actionType == FWP_ACTION_BLOCK)
        {
            Action = FWP_ACTION_BLOCK;
            Rights = (RightsBefore & FWPS_RIGHT_ACTION_WRITE) ? ClassifyOut->rights : 0;
            ClassifyOut->filterId = Filter->Runtime.filterId;
            if (!WfpFilterIsPolicy(Filter))
            {
                LastHardBlockId = Filter->Runtime.filterId;
                if (HardBlockId == 0)
                {
                    HardBlockId = Filter->Runtime.filterId;
                }
            }
            Decided = TRUE;
        }
        else if (ClassifyOut->actionType == FWP_ACTION_PERMIT)
        {
            if (RightsBefore & FWPS_RIGHT_ACTION_WRITE)
            {
                Action = FWP_ACTION_PERMIT;
                PermitFilter = Filter;
                HardBlockId = 0;
                LastHardBlockId = 0;
                Rights = ClassifyOut->rights;
                ClassifyOut->filterId = Filter->Runtime.filterId;
            }
            else
            {
                Action = Before;
            }
            Decided = TRUE;
        }
    }

    /* Overflow fail-closed (D-FAIL): classification could not see every matching filter.
     * At an ALE authorization layer this becomes block, enforced only in mode On (the
     * shim permits in Off); at inspection layers the verdict stands (permit) plus the
     * error event emitted below. */
    FilterAction = Action;
    if ((Overflow || AccessFailure) && WfpLayerIsAuthorizing(LayerId))
    {
        Action = FWP_ACTION_BLOCK;
        Rights &= ~FWPS_RIGHT_ACTION_WRITE;
    }

    /* A completed BLOCK whose filter did not come up again (its conditions no longer match, or
       a decision above it ended the walk) still blocks while the filter exists. In mode Off a
       BLOCK of the firewall policy does not decide, so the late ones are still looked at. */
    if (Context != NULL && Context->Resume != NULL && !Pended && HardBlockId == 0 &&
        (FilterAction != FWP_ACTION_BLOCK || !WfpModeEnforcing()))
    {
        for (Stored = 0; Stored < Context->Resume->Count; Stored++)
        {
            if ((StoredUsed & (1UL << Stored)) || Context->Resume->Verdicts[Stored].Action != FWP_ACTION_BLOCK)
            {
                continue;
            }
            KeAcquireSpinLock(&WfpLock, &OldIrql);
            /* An inspection callout's verdict is never arbitrated, consumed or not */
            Filter = WfpFindClassifyFilterLocked(Context->Resume->Verdicts[Stored].FilterId);
            StoredFilterExists = Filter != NULL &&
                                 Filter->Runtime.action.type != FWP_ACTION_CALLOUT_INSPECTION;
            BlockEnforced = StoredFilterExists && !WfpFilterIsPolicy(Filter);
            KeReleaseSpinLock(&WfpLock, OldIrql);
            if (StoredFilterExists)
            {
                Action = FWP_ACTION_BLOCK;
                Rights &= ~FWPS_RIGHT_ACTION_WRITE;
                ClassifyOut->filterId = Context->Resume->Verdicts[Stored].FilterId;
                FilterAction = FWP_ACTION_BLOCK;
                if (BlockEnforced)
                {
                    HardBlockId = Context->Resume->Verdicts[Stored].FilterId;
                }
                /* A policy BLOCK in mode Off: one of another filter may follow */
                if (BlockEnforced || WfpModeEnforcing())
                {
                    break;
                }
            }
        }
    }

    /* A BLOCK that was in place when a callout pended still blocks after the classifications
       that followed, unless a filter after it permitted explicitly (as one could have without the
       pend): a reauthorization does not see a filter that matches first classifications only. A
       PERMIT from before that BLOCK's filter had already lost to it, and one after it in the same
       sublayer would not have been evaluated: only a later sublayer could override it. */
    if (Context != NULL && Context->Resume != NULL && Context->Resume->StandingBlock != 0 && !Pended &&
        HardBlockId == 0 && (FilterAction != FWP_ACTION_BLOCK || !WfpModeEnforcing()))
    {
        KeAcquireSpinLock(&WfpLock, &OldIrql);
        Filter = WfpFindClassifyFilterLocked(Context->Resume->StandingBlock);
        StoredFilterExists = Filter != NULL &&
                             (PermitFilter == NULL || Filter->SubLayer == PermitFilter->SubLayer ||
                              !WfpFilterPrecedes(Filter, PermitFilter));
        BlockEnforced = StoredFilterExists && !WfpFilterIsPolicy(Filter);
        KeReleaseSpinLock(&WfpLock, OldIrql);
        if (StoredFilterExists)
        {
            Action = FWP_ACTION_BLOCK;
            Rights &= ~FWPS_RIGHT_ACTION_WRITE;
            ClassifyOut->filterId = Context->Resume->StandingBlock;
            FilterAction = FWP_ACTION_BLOCK;
            if (BlockEnforced)
            {
                HardBlockId = Context->Resume->StandingBlock;
            }
        }
    }

    Suppressed = FALSE;
    /* A pended classification is not a verdict: it is absorbed in either mode, and the
     * classification after its completion decides (and is suppressed or not).
     * Mode Off suppresses a block of a policy filter, and the block that stands in for a
     * failed classification; a block that a filter of no policy decided stays, whatever
     * blocked after it, and is reported as that filter's. */
    if (Action == FWP_ACTION_BLOCK && !WfpModeEnforcing() && !Pended)
    {
        Suppressed = HardBlockId == 0;
        if (Suppressed)
        {
            Action = FWP_ACTION_PERMIT;
        }
        else
        {
            ClassifyOut->filterId = HardBlockId;
        }
    }

    ClassifyOut->actionType = Action;
    ClassifyOut->rights = Rights;
    if (Pended)
    {
        ClassifyOut->flags |= FWPS_CLASSIFY_OUT_FLAG_ABSORB;
    }

    for (Index = 0; Index < Count; Index++)
    {
        WfpDereferenceFilter(Matches[Index]);
    }

    if (EntryIrql >= DISPATCH_LEVEL)
    {
        InterlockedIncrement64(&g_WfpClassifyAtDispatch);
    }
    else
    {
        InterlockedIncrement64(&g_WfpClassifyAtPassive);
    }
    {
        /* Best-effort high-water, kept consistent under concurrency via an interlocked max. */
        LONG Observed = (LONG)(Count + Dropped);
        LONG Prev = g_WfpMatchHighWater;
        while (Observed > Prev)
        {
            LONG Old = InterlockedCompareExchange(&g_WfpMatchHighWater, Observed, Prev);
            if (Old == Prev)
                break;
            Prev = Old;
        }
    }

    /* Events fire only when a filter matched (no match = permit, no event). Overflow is
     * a distinct classification ERROR, never a no-match; a would-block records that mode
     * Off let a real block verdict through (the Off/On A/B on one image). */
    if (Pended)
    {
        /* No event yet: the classification after the completion reports the verdict */
    }
    else if (Overflow || AccessFailure)
    {
        WfpEmitClassifyEvent(WfpEventClassifyError, LayerId, ClassifyOut->filterId,
                             0, 0, 0, 0, 0, 0);
    }
    else if (Count > 0)
    {
        if (Suppressed || Action == FWP_ACTION_BLOCK)
        {
            WfpEmitClassifyEvent(Suppressed ? WfpEventWouldBlock : WfpEventClassifyBlock,
                                 LayerId, ClassifyOut->filterId, 0, 0, 0, 0, 0, 0);
        }
        else if (ClassifyOut->filterId != 0)
        {
            WfpEmitClassifyEvent(WfpEventClassifyPermit, LayerId, ClassifyOut->filterId,
                                 0, 0, 0, 0, 0, 0);
        }
    }
}

/* ---------------- Enumeration: FwpmSubLayer/Callout/Filter*Enum0, FwpmSubLayerGetByKey0 ----------------

   An enumeration handle belongs to the session that created it, and goes with it. It is a snapshot
   of the objects that matched when it was created (by key for sublayers, by id for callouts and
   filters); each FwpmXxxEnum0 returns the next ones that still exist, as one allocation the caller
   frees with FwpmFreeMemory0: the array of pointers, then each copy. Everything is copied under
   WfpLock from nonpaged memory into a nonpaged allocation; the caller's template, which may be
   paged, is read before the lock is taken. */

#ifndef WFP_PEND_NO_RUST
/* wfp/pend-rs (filter_enum.rs): does a template with conditions select a filter */
INT32 __cdecl wfp_enum_filter_selected(UINT32 EnumType, const WFP_ENUM_COND *Filter, UINT32 FilterCount,
                                       const WFP_ENUM_COND *Template, UINT32 TemplateCount);
#endif

#define WFP_ENUM_SUBLAYER 1
#define WFP_ENUM_CALLOUT  2
#define WFP_ENUM_FILTER   3
#define WFP_ENUM_PROVIDER 4

typedef union _WFP_ENUM_ITEM
{
    GUID Key;
    UINT64 Id;
} WFP_ENUM_ITEM;

typedef struct _WFP_ENUM
{
    LIST_ENTRY Link;
    UINT64 Handle;      /* never reused, like session ids */
    UINT64 Session;
    UCHAR Kind;
    ULONG Count;
    ULONG Next;
    WFP_ENUM_ITEM Items[ANYSIZE_ARRAY];
} WFP_ENUM, *PWFP_ENUM;

/* Under WfpLock */
static LIST_ENTRY WfpEnums = { &WfpEnums, &WfpEnums };
static UINT64 WfpLastEnumHandle;

/* The filter part of a template, read from the caller before the lock */
typedef struct _WFP_FILTER_SELECT
{
    BOOLEAN AnyLayer;
    UINT16 LayerId;
    BOOLEAN HasProvider;
    GUID ProviderKey;
    BOOLEAN HasCallout;
    GUID CalloutKey;
    BOOLEAN ContextOnly;        /* providerContextTemplate: only filters with a provider context */
    UINT32 ActionMask;
    UINT32 EnumType;
    UINT32 Flags;
    ULONG CondCount;
    PWFP_ENUM_COND Conds;       /* nonpaged, with the bytes they point to */
    ULONG MaxFilterConds;       /* scratch for one filter's conditions, outside the lock */
    PWFP_ENUM_COND Scratch;
} WFP_FILTER_SELECT, *PWFP_FILTER_SELECT;

static
VOID
WfpCloseSessionEnums(
    _In_ UINT64 SessionId)
{
    LIST_ENTRY Closed;
    PLIST_ENTRY Entry, Next;
    PWFP_ENUM Enum;
    KIRQL OldIrql;

    InitializeListHead(&Closed);
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    for (Entry = WfpEnums.Flink; Entry != &WfpEnums; Entry = Next)
    {
        Next = Entry->Flink;
        Enum = CONTAINING_RECORD(Entry, WFP_ENUM, Link);
        if (Enum->Session == SessionId)
        {
            RemoveEntryList(&Enum->Link);
            InsertTailList(&Closed, &Enum->Link);
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    while (!IsListEmpty(&Closed))
    {
        ExFreePoolWithTag(CONTAINING_RECORD(RemoveHeadList(&Closed), WFP_ENUM, Link), WFP_TAG);
    }
}

static
PWFP_ENUM
WfpFindEnumLocked(
    _In_ PWFP_SESSION Session,
    _In_ HANDLE Handle,
    _In_ UCHAR Kind)
{
    PLIST_ENTRY Entry;
    PWFP_ENUM Enum;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (Entry = WfpEnums.Flink; Entry != &WfpEnums; Entry = Entry->Flink)
    {
        Enum = CONTAINING_RECORD(Entry, WFP_ENUM, Link);
        if ((ULONG_PTR)Enum->Handle == (ULONG_PTR)Handle)
        {
            return (Enum->Session == Session->Id && Enum->Kind == Kind) ? Enum : NULL;
        }
    }
    return NULL;
}

/* 128-bit keys of filter_enum.rs, low half first */
static
VOID
WfpKey(
    _Out_ UINT64 Key[2],
    _In_ UINT64 Low,
    _In_ UINT64 High)
{
    Key[0] = Low;
    Key[1] = High;
}

static
VOID
WfpKeyBigEndian(
    _Out_ UINT64 Key[2],
    _In_reads_(Count) const UCHAR *Bytes,
    _In_ ULONG Count)
{
    ULONG Index;

    Key[0] = Key[1] = 0;
    for (Index = 0; Index < Count; Index++)
    {
        Key[1] = (Key[1] << 8) | (Key[0] >> 56);
        Key[0] = (Key[0] << 8) | Bytes[Index];
    }
}

static
VOID
WfpKeyAdd(
    _Inout_ UINT64 Key[2],
    _In_ BOOLEAN Up)
{
    if (Up)
    {
        if (++Key[0] == 0)
        {
            Key[1]++;
        }
    }
    else
    {
        if (Key[0]-- == 0)
        {
            Key[1]--;
        }
    }
}

static
BOOLEAN
WfpKeyEqual(
    _In_ const UINT64 A[2],
    _In_ const UINT64 B[2])
{
    return A[0] == B[0] && A[1] == B[1];
}

/* The ordered key of a single value, and the smallest and largest keys of its type */
static
BOOLEAN
WfpOrderedKey(
    _In_ FWP_DATA_TYPE Type,
    _In_ const FWP_CONDITION_VALUE0 *Value,
    _Out_ UINT64 Key[2],
    _Out_ UINT64 Min[2],
    _Out_ UINT64 Max[2])
{
    static const UINT64 Sign = 0x8000000000000000ULL;
    INT64 Signed;
    ULONG Bits;

    WfpKey(Min, 0, 0);
    switch (Type)
    {
        case FWP_UINT8:  WfpKey(Key, Value->uint8, 0);  WfpKey(Max, MAXUCHAR, 0);  return TRUE;
        case FWP_UINT16: WfpKey(Key, Value->uint16, 0); WfpKey(Max, MAXUSHORT, 0); return TRUE;
        case FWP_UINT32: WfpKey(Key, Value->uint32, 0); WfpKey(Max, MAXULONG, 0);  return TRUE;
        case FWP_UINT64:
            if (Value->uint64 == NULL)
            {
                return FALSE;
            }
            WfpKey(Key, *Value->uint64, 0);
            WfpKey(Max, MAXULONG64, 0);
            return TRUE;

        case FWP_INT8:
        case FWP_INT16:
        case FWP_INT32:
        case FWP_INT64:
            /* signed: shifted by the sign bit, which keeps the order */
            switch (Type)
            {
                case FWP_INT8:  Signed = Value->int8;  Bits = 8;  break;
                case FWP_INT16: Signed = Value->int16; Bits = 16; break;
                case FWP_INT32: Signed = Value->int32; Bits = 32; break;
                default:
                    if (Value->int64 == NULL)
                    {
                        return FALSE;
                    }
                    Signed = *Value->int64;
                    Bits = 64;
                    break;
            }
            WfpKey(Key, (UINT64)Signed ^ Sign, 0);
            WfpKey(Min, (UINT64)(Bits == 64 ? MINLONG64 : -(1LL << (Bits - 1))) ^ Sign, 0);
            WfpKey(Max, (UINT64)(Bits == 64 ? MAXLONG64 : (1LL << (Bits - 1)) - 1) ^ Sign, 0);
            return TRUE;

        case FWP_BYTE_ARRAY16_TYPE:
            if (Value->byteArray16 == NULL)
            {
                return FALSE;
            }
            WfpKeyBigEndian(Key, Value->byteArray16->byteArray16, 16);
            WfpKey(Max, MAXULONG64, MAXULONG64);
            return TRUE;

        case FWP_BYTE_ARRAY6_TYPE:
            if (Value->byteArray6 == NULL)
            {
                return FALSE;
            }
            WfpKeyBigEndian(Key, Value->byteArray6->byteArray6, 6);
            WfpKey(Max, 0xFFFFFFFFFFFFULL, 0);
            return TRUE;

        default:
            return FALSE;
    }
}

/* One condition as one or two WFP_ENUM_CONDs (NOT_EQUAL is two intervals). Exact and opaque
   values point at the condition's own bytes: nonpaged for a filter, copied for a template. */
static
ULONG
WfpEnumConds(
    _In_ UINT16 Field,
    _In_ FWP_MATCH_TYPE Match,
    _In_ const FWP_CONDITION_VALUE0 *Value,
    _Out_writes_(2) WFP_ENUM_COND Out[2])
{
    UINT64 Key[2], Min[2], Max[2], High[2], Unused[2], Unused2[2];
    const FWP_V6_ADDR_AND_MASK *Mask6;
    const UCHAR *Bytes;
    SIZE_T Length;
    ULONG Index;

    RtlZeroMemory(Out, 2 * sizeof(*Out));
    Out[0].Field = Out[1].Field = Field;
    Out[0].MatchType = Out[1].MatchType = Match;

    if (Value->type == FWP_V4_ADDR_MASK && Value->v4AddrMask != NULL &&
        (Match == FWP_MATCH_EQUAL || Match == FWP_MATCH_NOT_EQUAL))
    {
        WfpKey(Out[0].Low, Value->v4AddrMask->addr & Value->v4AddrMask->mask, 0);
        WfpKey(Out[0].High, (Value->v4AddrMask->addr | ~Value->v4AddrMask->mask) & MAXULONG, 0);
        WfpKey(Min, 0, 0);
        WfpKey(Max, MAXULONG, 0);
        goto Interval;
    }
    if (Value->type == FWP_V6_ADDR_MASK && Value->v6AddrMask != NULL &&
        Value->v6AddrMask->prefixLength <= 128 && (Match == FWP_MATCH_EQUAL || Match == FWP_MATCH_NOT_EQUAL))
    {
        Mask6 = Value->v6AddrMask;
        WfpKeyBigEndian(Out[0].Low, Mask6->addr, 16);
        WfpKeyBigEndian(Out[0].High, Mask6->addr, 16);
        for (Index = Mask6->prefixLength; Index < 128; Index++)
        {
            /* bit Index from the top: word 1 holds bits 0..63 */
            if (Index < 64)
            {
                Out[0].Low[1] &= ~(1ULL << (63 - Index));
                Out[0].High[1] |= 1ULL << (63 - Index);
            }
            else
            {
                Out[0].Low[0] &= ~(1ULL << (127 - Index));
                Out[0].High[0] |= 1ULL << (127 - Index);
            }
        }
        WfpKey(Min, 0, 0);
        WfpKey(Max, MAXULONG64, MAXULONG64);
        goto Interval;
    }
    if (Value->type == FWP_RANGE_TYPE && Value->rangeValue != NULL && Match == FWP_MATCH_RANGE &&
        WfpOrderedKey(Value->rangeValue->valueLow.type, (const FWP_CONDITION_VALUE0 *)&Value->rangeValue->valueLow, Key, Min, Max) &&
        WfpOrderedKey(Value->rangeValue->valueHigh.type, (const FWP_CONDITION_VALUE0 *)&Value->rangeValue->valueHigh, High, Unused, Unused2))
    {
        RtlCopyMemory(Out[0].Low, Key, sizeof(Key));
        RtlCopyMemory(Out[0].High, High, sizeof(High));
        Out[0].Kind = WFP_ENUM_COND_INTERVAL;
        return 1;
    }

    if (WfpOrderedKey(Value->type, Value, Key, Min, Max))
    {
        RtlCopyMemory(Out[0].Low, Key, sizeof(Key));
        RtlCopyMemory(Out[0].High, Key, sizeof(Key));
        switch (Match)
        {
            case FWP_MATCH_EQUAL:
            case FWP_MATCH_EQUAL_CASE_INSENSITIVE:
            case FWP_MATCH_NOT_EQUAL:
                goto Interval;
            case FWP_MATCH_GREATER:
            case FWP_MATCH_GREATER_OR_EQUAL:
                RtlCopyMemory(Out[0].High, Max, sizeof(Max));
                if (Match == FWP_MATCH_GREATER)
                {
                    if (WfpKeyEqual(Key, Max))
                    {
                        WfpKey(Out[0].Low, 1, 0);   /* nothing is greater: empty */
                        WfpKey(Out[0].High, 0, 0);
                    }
                    else
                    {
                        WfpKeyAdd(Out[0].Low, TRUE);
                    }
                }
                return 1;
            case FWP_MATCH_LESS:
            case FWP_MATCH_LESS_OR_EQUAL:
                RtlCopyMemory(Out[0].Low, Min, sizeof(Min));
                if (Match == FWP_MATCH_LESS)
                {
                    if (WfpKeyEqual(Key, Min))
                    {
                        WfpKey(Out[0].Low, 1, 0);
                        WfpKey(Out[0].High, 0, 0);
                    }
                    else
                    {
                        WfpKeyAdd(Out[0].High, FALSE);
                    }
                }
                return 1;
            default:
                break;
        }
    }

    /* not an interval: an exact value for EQUAL of a byte value, else opaque */
    Length = WfpBytes(Value->type, Value, &Bytes);
    if (Bytes != NULL && (Match == FWP_MATCH_EQUAL || Match == FWP_MATCH_EQUAL_CASE_INSENSITIVE))
    {
        Out[0].Kind = WFP_ENUM_COND_EXACT;
        Out[0].Flags = Match == FWP_MATCH_EQUAL_CASE_INSENSITIVE ? WFP_ENUM_COND_CASE_INSENSITIVE : 0;
        Out[0].Data = Bytes;
        Out[0].Length = (UINT32)Length;
        return 1;
    }
    if (Bytes == NULL)
    {
        switch (Value->type)
        {
            case FWP_UINT64:
            case FWP_INT64:
            case FWP_DOUBLE:
                Bytes = (const UCHAR *)Value->uint64;
                Length = sizeof(UINT64);
                break;
            case FWP_V4_ADDR_MASK:
                Bytes = (const UCHAR *)Value->v4AddrMask;
                Length = sizeof(FWP_V4_ADDR_AND_MASK);
                break;
            case FWP_V6_ADDR_MASK:
                Bytes = (const UCHAR *)Value->v6AddrMask;
                Length = sizeof(FWP_V6_ADDR_AND_MASK);
                break;
            case FWP_EMPTY:
            case FWP_RANGE_TYPE:
                Length = 0;
                break;
            default:
                /* the small values are held in the union itself */
                Bytes = (const UCHAR *)&Value->uint32;
                Length = sizeof(UINT32);
                break;
        }
        if (Bytes == NULL)
        {
            Length = 0;
        }
    }
    /* opaque: identical only with the same match type, value type and bytes */
    Out[0].Kind = WFP_ENUM_COND_OPAQUE;
    Out[0].Flags = (UCHAR)Value->type;
    Out[0].Data = Bytes;
    Out[0].Length = (UINT32)Length;
    return 1;

Interval:
    Out[0].Kind = WFP_ENUM_COND_INTERVAL;
    if (Match != FWP_MATCH_NOT_EQUAL)
    {
        return 1;
    }
    /* everything but [Low, High]: [Min, Low - 1] and [High + 1, Max], either possibly empty */
    Out[1] = Out[0];
    RtlCopyMemory(Out[1].Low, Out[0].High, sizeof(Out[1].Low));
    RtlCopyMemory(Out[1].High, Max, sizeof(Max));
    if (WfpKeyEqual(Out[0].High, Max))
    {
        WfpKey(Out[1].Low, 1, 0);
        WfpKey(Out[1].High, 0, 0);
    }
    else
    {
        WfpKeyAdd(Out[1].Low, TRUE);
    }
    RtlCopyMemory(Out[0].High, Out[0].Low, sizeof(Out[0].High));
    RtlCopyMemory(Out[0].Low, Min, sizeof(Min));
    if (WfpKeyEqual(Out[0].High, Min))
    {
        WfpKey(Out[0].Low, 1, 0);
        WfpKey(Out[0].High, 0, 0);
    }
    else
    {
        WfpKeyAdd(Out[0].High, FALSE);
    }
    return 2;
}

static
NTSTATUS
WfpPrepareFilterSelect(
    _In_opt_ const FWPM_FILTER_ENUM_TEMPLATE0 *Template,
    _Out_ PWFP_FILTER_SELECT Select)
{
    static const GUID Zero;
    const FWPM_FILTER_CONDITION0 *Condition;
    WFP_ENUM_COND Two[2];
    SIZE_T Bytes, Length;
    ULONG Index, Count, Made;
    UINT16 FieldId;
    NTSTATUS Status;

    RtlZeroMemory(Select, sizeof(*Select));
    Select->AnyLayer = TRUE;
    Select->ActionMask = MAXULONG;
    Select->EnumType = FWP_FILTER_ENUM_OVERLAPPING;
    if (Template == NULL)
    {
        return STATUS_SUCCESS;
    }

    if (Template->enumType >= FWP_FILTER_ENUM_TYPE_MAX)
    {
        return STATUS_FWP_INVALID_ENUMERATOR;
    }
    if (Template->flags & ~FWP_FILTER_ENUM_VALID_FLAGS)
    {
        return STATUS_FWP_INVALID_FLAGS;
    }
    if (Template->numFilterConditions != 0 && Template->filterCondition == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!IsEqualGUID(&Template->layerKey, &Zero))
    {
        if (!WfpFindLayer(&Template->layerKey, &Select->LayerId))
        {
            return STATUS_FWP_LAYER_NOT_FOUND;
        }
        Select->AnyLayer = FALSE;
    }
    else if (Template->numFilterConditions != 0)
    {
        /* condition fields belong to a layer */
        return STATUS_FWP_LAYER_NOT_FOUND;
    }
    if (Template->providerKey != NULL)
    {
        Select->HasProvider = TRUE;
        Select->ProviderKey = *Template->providerKey;
    }
    if (Template->calloutKey != NULL)
    {
        Select->HasCallout = TRUE;
        Select->CalloutKey = *Template->calloutKey;
    }
    Select->ContextOnly = Template->providerContextTemplate != NULL;
    Select->ActionMask = Template->actionMask;
    Select->EnumType = Template->enumType;
    Select->Flags = Template->flags;

    /* the conditions, with copies of the bytes they compare (the template may be paged) */
    Count = 0;
    Bytes = 0;
    for (Index = 0; Index < Template->numFilterConditions; Index++)
    {
        Condition = &Template->filterCondition[Index];
        if (!WfpFindField(Select->LayerId, &Condition->fieldKey, &FieldId))
        {
            return STATUS_FWP_CONDITION_NOT_FOUND;
        }
        if (Condition->matchType >= FWP_MATCH_TYPE_MAX)
        {
            return STATUS_FWP_MATCH_TYPE_MISMATCH;
        }
        Status = WfpValueSize(Condition->conditionValue.type, &Condition->conditionValue, &Length);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
        Made = WfpEnumConds(FieldId, Condition->matchType, &Condition->conditionValue, Two);
        Count += Made;
        Bytes += Two[0].Length + (Made > 1 ? Two[1].Length : 0);
    }
    if (Count == 0)
    {
        return STATUS_SUCCESS;
    }
#ifdef WFP_PEND_NO_RUST
    /* the template conditions are compared in Rust (filter_enum.rs) */
    (VOID)Bytes;
    return STATUS_NOT_SUPPORTED;
#else
    {
        ULONG Index2;
        PUCHAR Cursor;

        Select->Conds = ExAllocatePoolWithTag(NonPagedPoolNx, Count * sizeof(WFP_ENUM_COND) + Bytes, WFP_TAG);
        if (Select->Conds == NULL)
        {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        Cursor = (PUCHAR)(Select->Conds + Count);
        Count = 0;
        for (Index = 0; Index < Template->numFilterConditions; Index++)
        {
            Condition = &Template->filterCondition[Index];
            WfpFindField(Select->LayerId, &Condition->fieldKey, &FieldId);
            Made = WfpEnumConds(FieldId, Condition->matchType, &Condition->conditionValue, Two);
            for (Index2 = 0; Index2 < Made; Index2++)
            {
                Select->Conds[Count++] = Two[Index2];
            }
        }
        /* WfpEnumConds made at most one with bytes per condition, always the first: copy them */
        for (Index = 0; Index < Count; Index++)
        {
            if (Select->Conds[Index].Length != 0 && Select->Conds[Index].Data != NULL)
            {
                RtlCopyMemory(Cursor, Select->Conds[Index].Data, Select->Conds[Index].Length);
                Select->Conds[Index].Data = Cursor;
                Cursor += Select->Conds[Index].Length;
            }
        }
        Select->CondCount = Count;
        return STATUS_SUCCESS;
    }
#endif
}

static
BOOLEAN
WfpFilterSelectedLocked(
    _In_ PWFP_FILTER Filter,
    _In_ PWFP_FILTER_SELECT Select)
{
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    if (Filter->State & WFP_STATE_DELETE_PENDING)
    {
        return FALSE;
    }
    if (!Select->AnyLayer && Filter->LayerId != Select->LayerId)
    {
        return FALSE;
    }
    if (Select->HasProvider &&
        !(Filter->Mgmt != NULL && Filter->Mgmt->HasProvider && IsEqualGUID(&Filter->Mgmt->ProviderKey, &Select->ProviderKey)))
    {
        return FALSE;
    }
    if ((Filter->Runtime.action.type & Select->ActionMask) == 0)
    {
        return FALSE;
    }
    if (Select->HasCallout && (Filter->Callout == NULL || !IsEqualGUID(&Filter->Callout->Key, &Select->CalloutKey)))
    {
        return FALSE;
    }
    if (Select->ContextOnly)
    {
        /* only filters with a provider context: FwpmFilterAdd0 refuses those, so there are none */
        return FALSE;
    }
    if ((Select->Flags & FWP_FILTER_ENUM_FLAG_BEST_TERMINATING_MATCH) &&
        !(Filter->Runtime.action.type & FWP_ACTION_FLAG_TERMINATING))
    {
        return FALSE;
    }
    /* the template conditions, if any, are compared by WfpFilterConditionsSelected */
    return TRUE;
}

/* Does the template's conditions select the filter? At PASSIVE_LEVEL, outside WfpLock: the
   comparison grows with the product of the condition counts, so it must not hold the spin lock.
   The caller holds a reference on the filter, whose conditions do not change once it is added. */
static
BOOLEAN
WfpFilterConditionsSelected(
    _In_ PWFP_FILTER Filter,
    _Inout_ PWFP_FILTER_SELECT Select)
{
#ifdef WFP_PEND_NO_RUST
    UNREFERENCED_PARAMETER(Filter);
    return Select->CondCount == 0;
#else
    ULONG Index, Count;

    PAGED_CODE();

    if (Select->CondCount == 0)
    {
        /* a template without conditions covers all traffic: every filter is inside it and meets it */
        return TRUE;
    }
    if (Select->Scratch == NULL || Filter->Runtime.numFilterConditions > Select->MaxFilterConds)
    {
        return FALSE;
    }
    Count = 0;
    for (Index = 0; Index < Filter->Runtime.numFilterConditions; Index++)
    {
        Count += WfpEnumConds(Filter->Runtime.filterCondition[Index].fieldId,
                              Filter->Runtime.filterCondition[Index].matchType,
                              &Filter->Runtime.filterCondition[Index].conditionValue,
                              &Select->Scratch[Count]);
    }
    return wfp_enum_filter_selected(Select->EnumType, Select->Scratch, Count, Select->Conds, Select->CondCount) == 1;
#endif
}

static
PWFP_ENUM
WfpAllocateEnumLocked(
    _In_ PWFP_SESSION Session,
    _In_ UCHAR Kind,
    _In_ ULONG Count)
{
    PWFP_ENUM Enum;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    Enum = ExAllocatePoolWithTag(NonPagedPoolNx,
                                 FIELD_OFFSET(WFP_ENUM, Items) + max(Count, 1) * sizeof(WFP_ENUM_ITEM),
                                 WFP_TAG);
    if (Enum == NULL)
    {
        return NULL;
    }
    RtlZeroMemory(Enum, FIELD_OFFSET(WFP_ENUM, Items));
    Enum->Handle = ++WfpLastEnumHandle;
    Enum->Session = Session->Id;
    Enum->Kind = Kind;
    Enum->Count = Count;
    return Enum;
}

/* The object an enumeration item names, if it is still there */
static
PVOID
WfpEnumObjectLocked(
    _In_ UCHAR Kind,
    _In_ const WFP_ENUM_ITEM *Item)
{
    PWFP_CALLOUT Callout;
    PWFP_PROVIDER Provider;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    switch (Kind)
    {
        case WFP_ENUM_SUBLAYER:
            return WfpFindSubLayerLocked(&Item->Key);

        case WFP_ENUM_CALLOUT:
            Callout = WfpFindCalloutById((UINT32)Item->Id);
            if (Callout == NULL || !Callout->Added || (Callout->State & WFP_STATE_DELETE_PENDING))
            {
                return NULL;
            }
            return Callout;

        case WFP_ENUM_PROVIDER:
            Provider = WfpFindProviderLocked(&Item->Key);
            if (Provider == NULL || (Provider->State & WFP_STATE_DELETE_PENDING))
            {
                return NULL;
            }
            return Provider;

        default:
            return WfpFindFilterLocked(NULL, Item->Id);
    }
}

static
SIZE_T
WfpEnumOutSize(
    _In_ UCHAR Kind,
    _In_ PVOID Object)
{
    switch (Kind)
    {
        case WFP_ENUM_SUBLAYER:
            return ALIGN_UP_BY(sizeof(FWPM_SUBLAYER0), sizeof(UINT64)) + WfpMgmtOutSize(((PWFP_SUBLAYER)Object)->Mgmt);

        case WFP_ENUM_CALLOUT:
            return ALIGN_UP_BY(sizeof(FWPM_CALLOUT0), sizeof(UINT64)) + WfpMgmtOutSize(((PWFP_CALLOUT)Object)->Mgmt);

        case WFP_ENUM_PROVIDER:
            return ALIGN_UP_BY(sizeof(FWPM_PROVIDER0), sizeof(UINT64)) +
                   WfpMgmtOutSize(((PWFP_PROVIDER)Object)->Mgmt) +
                   ALIGN_UP_BY(((PWFP_PROVIDER)Object)->ServiceNameBytes, sizeof(UINT64));

        default:
            return WfpFilterOutSize(Object);
    }
}

/* Out has WfpEnumOutSize bytes, 8-aligned */
static
VOID
WfpEnumOut(
    _In_ UCHAR Kind,
    _In_ PVOID Object,
    _Out_ PVOID Out)
{
    PWFP_SUBLAYER SubLayer;
    PWFP_CALLOUT Callout;
    PWFP_PROVIDER Provider;
    FWPM_SUBLAYER0 *SubLayerOut;
    FWPM_CALLOUT0 *CalloutOut;
    FWPM_PROVIDER0 *ProviderOut;
    GUID *NoProviderKey;
    PUCHAR Cursor;

    switch (Kind)
    {
        case WFP_ENUM_SUBLAYER:
            SubLayer = Object;
            SubLayerOut = Out;
            RtlZeroMemory(SubLayerOut, sizeof(*SubLayerOut));
            SubLayerOut->subLayerKey = SubLayer->Key;
            SubLayerOut->flags = SubLayer->Mgmt != NULL ? SubLayer->Mgmt->Flags : 0;
            SubLayerOut->weight = SubLayer->Weight;
            Cursor = (PUCHAR)Out + ALIGN_UP_BY(sizeof(FWPM_SUBLAYER0), sizeof(UINT64));
            WfpMgmtOut(SubLayer->Mgmt, &SubLayerOut->displayData, &SubLayerOut->providerKey,
                       &SubLayerOut->providerData, &Cursor);
            break;

        case WFP_ENUM_CALLOUT:
            Callout = Object;
            CalloutOut = Out;
            RtlZeroMemory(CalloutOut, sizeof(*CalloutOut));
            CalloutOut->calloutKey = Callout->Key;
            CalloutOut->flags = Callout->Mgmt != NULL ? Callout->Mgmt->Flags : 0;
            /* set by the engine, not by the caller: a callout driver has registered it */
            CalloutOut->flags &= ~FWPM_CALLOUT_FLAG_REGISTERED;
            if (Callout->Registered)
            {
                CalloutOut->flags |= FWPM_CALLOUT_FLAG_REGISTERED;
            }
            CalloutOut->applicableLayer = WfpLayers[Callout->LayerId].Key;
            CalloutOut->calloutId = Callout->Id;
            Cursor = (PUCHAR)Out + ALIGN_UP_BY(sizeof(FWPM_CALLOUT0), sizeof(UINT64));
            WfpMgmtOut(Callout->Mgmt, &CalloutOut->displayData, &CalloutOut->providerKey,
                       &CalloutOut->providerData, &Cursor);
            break;

        case WFP_ENUM_PROVIDER:
            Provider = Object;
            ProviderOut = Out;
            RtlZeroMemory(ProviderOut, sizeof(*ProviderOut));
            ProviderOut->providerKey = Provider->Key;
            ProviderOut->flags = Provider->Mgmt != NULL ? Provider->Mgmt->Flags : 0;
            Cursor = (PUCHAR)Out + ALIGN_UP_BY(sizeof(FWPM_PROVIDER0), sizeof(UINT64));
            /* WfpMgmtOut hands back the provider key an object points AT, which a provider does
             * not have: WfpMgmtFill was given NULL for it, so it is always NULL here. */
            WfpMgmtOut(Provider->Mgmt, &ProviderOut->displayData, &NoProviderKey,
                       &ProviderOut->providerData, &Cursor);
            ASSERT(NoProviderKey == NULL);
            if (Provider->ServiceNameBytes != 0)
            {
                ProviderOut->serviceName = (PWSTR)Cursor;
                RtlCopyMemory(Cursor, Provider->ServiceName, Provider->ServiceNameBytes);
            }
            break;

        default:
            WfpFilterOut(Object, Out);
            break;
    }
}

static
NTSTATUS
WfpEnumNext(
    _In_ HANDLE EngineHandle,
    _In_ HANDLE EnumHandle,
    _In_ UCHAR Kind,
    _In_ UINT32 Requested,
    _Out_ PVOID **Entries,
    _Out_ UINT32 *Returned)
{
    PWFP_SESSION Session;
    PWFP_ENUM Enum;
    PVOID Object, *Block = NULL;
    SIZE_T Size = 0, Head;
    ULONG Index, End, Taken = 0;
    NTSTATUS Status = STATUS_SUCCESS;
    PUCHAR Cursor;
    KIRQL OldIrql;

    if (Entries == NULL || Returned == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *Entries = NULL;
    *Returned = 0;

    WfpInitialize();
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Session = WfpFindSessionLocked(EngineHandle);
    Enum = Session != NULL ? WfpFindEnumLocked(Session, EnumHandle, Kind) : NULL;
    if (Enum == NULL)
    {
        KeReleaseSpinLock(&WfpLock, OldIrql);
        return STATUS_INVALID_HANDLE;
    }

    for (Index = Enum->Next; Index < Enum->Count && Taken < Requested; Index++)
    {
        Object = WfpEnumObjectLocked(Kind, &Enum->Items[Index]);
        if (Object != NULL)
        {
            Size += WfpEnumOutSize(Kind, Object);
            Taken++;
        }
    }
    End = Index;

    if (Taken != 0)
    {
        Head = ALIGN_UP_BY(Taken * sizeof(PVOID), sizeof(UINT64));
        Block = ExAllocatePoolWithTag(NonPagedPoolNx, Head + Size, WFP_TAG);
        if (Block == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            Cursor = (PUCHAR)Block + Head;
            Taken = 0;
            for (Index = Enum->Next; Index < End; Index++)
            {
                Object = WfpEnumObjectLocked(Kind, &Enum->Items[Index]);
                if (Object != NULL)
                {
                    Block[Taken++] = Cursor;
                    WfpEnumOut(Kind, Object, Cursor);
                    Cursor += WfpEnumOutSize(Kind, Object);
                }
            }
        }
    }
    if (NT_SUCCESS(Status))
    {
        Enum->Next = End;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (NT_SUCCESS(Status))
    {
        *Entries = Block;
        *Returned = Taken;
    }
    return Status;
}

static
NTSTATUS
WfpEnumDestroy(
    _In_ HANDLE EngineHandle,
    _In_ HANDLE EnumHandle,
    _In_ UCHAR Kind)
{
    PWFP_SESSION Session;
    PWFP_ENUM Enum;
    KIRQL OldIrql;

    WfpInitialize();
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Session = WfpFindSessionLocked(EngineHandle);
    Enum = Session != NULL ? WfpFindEnumLocked(Session, EnumHandle, Kind) : NULL;
    if (Enum != NULL)
    {
        RemoveEntryList(&Enum->Link);
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    if (Enum == NULL)
    {
        return STATUS_INVALID_HANDLE;
    }
    ExFreePoolWithTag(Enum, WFP_TAG);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
FwpmProviderGetByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key,
    _Outptr_ FWPM_PROVIDER0 **provider)
{
    PWFP_PROVIDER Provider;
    FWPM_PROVIDER0 *Copy = NULL;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    if (key == NULL || provider == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *provider = NULL;

    WfpInitialize();
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (WfpFindSessionLocked(engineHandle) == NULL)
    {
        Status = STATUS_INVALID_HANDLE;
    }
    else if ((Provider = WfpFindProviderLocked(key)) == NULL ||
             (Provider->State & WFP_STATE_DELETE_PENDING))
    {
        Status = STATUS_FWP_PROVIDER_NOT_FOUND;
    }
    else
    {
        Copy = ExAllocatePoolWithTag(NonPagedPoolNx, WfpEnumOutSize(WFP_ENUM_PROVIDER, Provider), WFP_TAG);
        if (Copy == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            WfpEnumOut(WFP_ENUM_PROVIDER, Provider, Copy);
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    *provider = Copy;
    return Status;
}

NTSTATUS
NTAPI
FwpmProviderCreateEnumHandle0(
    _In_ HANDLE engineHandle,
    _In_opt_ const FWPM_PROVIDER_ENUM_TEMPLATE0 *enumTemplate,
    _Out_ HANDLE *enumHandle)
{
    PWFP_PROVIDER Provider;
    PWFP_SESSION Session;
    PWFP_ENUM Enum = NULL;
    PLIST_ENTRY Entry;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Pass, Count;
    KIRQL OldIrql;

    /* FWPM_PROVIDER_ENUM_TEMPLATE0 is a single reserved field: there is nothing to select on, and
     * Windows enumerates every provider whether a template is given or not. */
    UNREFERENCED_PARAMETER(enumTemplate);

    if (enumHandle == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *enumHandle = NULL;

    WfpInitialize();
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Session = WfpFindSessionLocked(engineHandle);
    if (Session == NULL)
    {
        Status = STATUS_INVALID_HANDLE;
    }
    for (Pass = 0; NT_SUCCESS(Status) && Pass < 2; Pass++)
    {
        Count = 0;
        for (Entry = WfpProviders.Flink; Entry != &WfpProviders; Entry = Entry->Flink)
        {
            Provider = CONTAINING_RECORD(Entry, WFP_PROVIDER, Link);
            if (Provider->State & WFP_STATE_DELETE_PENDING)
            {
                continue;
            }
            if (Pass == 1)
            {
                Enum->Items[Count].Key = Provider->Key;
            }
            Count++;
        }
        if (Pass == 0 && (Enum = WfpAllocateEnumLocked(Session, WFP_ENUM_PROVIDER, Count)) == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (NT_SUCCESS(Status))
    {
        InsertTailList(&WfpEnums, &Enum->Link);
        *enumHandle = (HANDLE)(ULONG_PTR)Enum->Handle;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return Status;
}

NTSTATUS
NTAPI
FwpmProviderEnum0(
    _In_ HANDLE engineHandle,
    _In_ HANDLE enumHandle,
    _In_ UINT32 numEntriesRequested,
    _Outptr_result_buffer_(*numEntriesReturned) FWPM_PROVIDER0 ***entries,
    _Out_ UINT32 *numEntriesReturned)
{
    return WfpEnumNext(engineHandle, enumHandle, WFP_ENUM_PROVIDER, numEntriesRequested,
                       (PVOID **)entries, numEntriesReturned);
}

NTSTATUS
NTAPI
FwpmProviderDestroyEnumHandle0(
    _In_ HANDLE engineHandle,
    _Inout_ HANDLE enumHandle)
{
    return WfpEnumDestroy(engineHandle, enumHandle, WFP_ENUM_PROVIDER);
}

NTSTATUS
NTAPI
FwpmSubLayerGetByKey0(
    _In_ HANDLE engineHandle,
    _In_ const GUID *key,
    _Outptr_ FWPM_SUBLAYER0 **subLayer)
{
    PWFP_SUBLAYER SubLayer;
    FWPM_SUBLAYER0 *Copy = NULL;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    if (key == NULL || subLayer == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *subLayer = NULL;

    WfpInitialize();
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (WfpFindSessionLocked(engineHandle) == NULL)
    {
        Status = STATUS_INVALID_HANDLE;
    }
    else if ((SubLayer = WfpFindSubLayerLocked(key)) == NULL)
    {
        Status = STATUS_FWP_SUBLAYER_NOT_FOUND;
    }
    else
    {
        Copy = ExAllocatePoolWithTag(NonPagedPoolNx, WfpEnumOutSize(WFP_ENUM_SUBLAYER, SubLayer), WFP_TAG);
        if (Copy == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            WfpEnumOut(WFP_ENUM_SUBLAYER, SubLayer, Copy);
        }
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    *subLayer = Copy;
    return Status;
}

NTSTATUS
NTAPI
FwpmSubLayerCreateEnumHandle0(
    _In_ HANDLE engineHandle,
    _In_opt_ const FWPM_SUBLAYER_ENUM_TEMPLATE0 *enumTemplate,
    _Out_ HANDLE *enumHandle)
{
    PWFP_SUBLAYER SubLayer;
    PWFP_SESSION Session;
    PWFP_ENUM Enum = NULL;
    PLIST_ENTRY Entry;
    BOOLEAN HasProvider = FALSE;
    GUID Provider;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Pass, Count;
    KIRQL OldIrql;

    if (enumHandle == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *enumHandle = NULL;
    if (enumTemplate != NULL && enumTemplate->providerKey != NULL)
    {
        HasProvider = TRUE;
        Provider = *enumTemplate->providerKey;
    }

    WfpInitialize();
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Session = WfpFindSessionLocked(engineHandle);
    if (Session == NULL)
    {
        Status = STATUS_INVALID_HANDLE;
    }
    for (Pass = 0; NT_SUCCESS(Status) && Pass < 2; Pass++)
    {
        Count = 0;
        for (Entry = WfpSubLayers.Flink; Entry != &WfpSubLayers; Entry = Entry->Flink)
        {
            SubLayer = CONTAINING_RECORD(Entry, WFP_SUBLAYER, Link);
            if ((SubLayer->State & WFP_STATE_DELETE_PENDING) ||
                (HasProvider && !(SubLayer->Mgmt != NULL && SubLayer->Mgmt->HasProvider &&
                                  IsEqualGUID(&SubLayer->Mgmt->ProviderKey, &Provider))))
            {
                continue;
            }
            if (Pass == 1)
            {
                Enum->Items[Count].Key = SubLayer->Key;
            }
            Count++;
        }
        if (Pass == 0 && (Enum = WfpAllocateEnumLocked(Session, WFP_ENUM_SUBLAYER, Count)) == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (NT_SUCCESS(Status))
    {
        InsertTailList(&WfpEnums, &Enum->Link);
        *enumHandle = (HANDLE)(ULONG_PTR)Enum->Handle;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return Status;
}

NTSTATUS
NTAPI
FwpmSubLayerEnum0(
    _In_ HANDLE engineHandle,
    _In_ HANDLE enumHandle,
    _In_ UINT32 numEntriesRequested,
    _Outptr_result_buffer_(*numEntriesReturned) FWPM_SUBLAYER0 ***entries,
    _Out_ UINT32 *numEntriesReturned)
{
    return WfpEnumNext(engineHandle, enumHandle, WFP_ENUM_SUBLAYER, numEntriesRequested,
                       (PVOID **)entries, numEntriesReturned);
}

NTSTATUS
NTAPI
FwpmSubLayerDestroyEnumHandle0(
    _In_ HANDLE engineHandle,
    _Inout_ HANDLE enumHandle)
{
    return WfpEnumDestroy(engineHandle, enumHandle, WFP_ENUM_SUBLAYER);
}

NTSTATUS
NTAPI
FwpmCalloutCreateEnumHandle0(
    _In_ HANDLE engineHandle,
    _In_opt_ const FWPM_CALLOUT_ENUM_TEMPLATE0 *enumTemplate,
    _Out_ HANDLE *enumHandle)
{
    static const GUID Zero;
    PWFP_CALLOUT Callout;
    PWFP_SESSION Session;
    PWFP_ENUM Enum = NULL;
    PLIST_ENTRY Entry;
    BOOLEAN HasProvider = FALSE, AnyLayer = TRUE;
    UINT16 LayerId = 0;
    GUID Provider;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Pass, Count;
    KIRQL OldIrql;

    if (enumHandle == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *enumHandle = NULL;
    if (enumTemplate != NULL)
    {
        if (enumTemplate->providerKey != NULL)
        {
            HasProvider = TRUE;
            Provider = *enumTemplate->providerKey;
        }
        if (!IsEqualGUID(&enumTemplate->layerKey, &Zero))
        {
            if (!WfpFindLayer(&enumTemplate->layerKey, &LayerId))
            {
                return STATUS_FWP_LAYER_NOT_FOUND;
            }
            AnyLayer = FALSE;
        }
    }

    WfpInitialize();
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    Session = WfpFindSessionLocked(engineHandle);
    if (Session == NULL)
    {
        Status = STATUS_INVALID_HANDLE;
    }
    for (Pass = 0; NT_SUCCESS(Status) && Pass < 2; Pass++)
    {
        Count = 0;
        for (Entry = WfpCallouts.Flink; Entry != &WfpCallouts; Entry = Entry->Flink)
        {
            Callout = CONTAINING_RECORD(Entry, WFP_CALLOUT, Link);
            /* only management objects: a callout a driver registered but nobody added is not one */
            if (!Callout->Added || (Callout->State & WFP_STATE_DELETE_PENDING) ||
                (!AnyLayer && Callout->LayerId != LayerId) ||
                (HasProvider && !(Callout->Mgmt != NULL && Callout->Mgmt->HasProvider &&
                                  IsEqualGUID(&Callout->Mgmt->ProviderKey, &Provider))))
            {
                continue;
            }
            if (Pass == 1)
            {
                Enum->Items[Count].Id = Callout->Id;
            }
            Count++;
        }
        if (Pass == 0 && (Enum = WfpAllocateEnumLocked(Session, WFP_ENUM_CALLOUT, Count)) == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (NT_SUCCESS(Status))
    {
        InsertTailList(&WfpEnums, &Enum->Link);
        *enumHandle = (HANDLE)(ULONG_PTR)Enum->Handle;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);
    return Status;
}

NTSTATUS
NTAPI
FwpmCalloutEnum0(
    _In_ HANDLE engineHandle,
    _In_ HANDLE enumHandle,
    _In_ UINT32 numEntriesRequested,
    _Outptr_result_buffer_(*numEntriesReturned) FWPM_CALLOUT0 ***entries,
    _Out_ UINT32 *numEntriesReturned)
{
    return WfpEnumNext(engineHandle, enumHandle, WFP_ENUM_CALLOUT, numEntriesRequested,
                       (PVOID **)entries, numEntriesReturned);
}

NTSTATUS
NTAPI
FwpmCalloutDestroyEnumHandle0(
    _In_ HANDLE engineHandle,
    _Inout_ HANDLE enumHandle)
{
    return WfpEnumDestroy(engineHandle, enumHandle, WFP_ENUM_CALLOUT);
}

NTSTATUS
NTAPI
FwpmFilterCreateEnumHandle0(
    _In_ HANDLE engineHandle,
    _In_opt_ const FWPM_FILTER_ENUM_TEMPLATE0 *enumTemplate,
    _Out_ HANDLE *enumHandle)
{
    WFP_FILTER_SELECT Select;
    PWFP_SESSION Session;
    PWFP_FILTER Filter, *Candidates = NULL;
    PWFP_ENUM Enum = NULL;
    PLIST_ENTRY Entry;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Index, Count = 0, Selected = 0, Examined = 0, Most = 0;
    KIRQL OldIrql;

    PAGED_CODE();

    if (enumHandle == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *enumHandle = NULL;

    WfpInitialize();
    Status = WfpPrepareFilterSelect(enumTemplate, &Select);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    /* Under the lock, only the checks that cost a constant per filter: the candidates are
       referenced and kept in precedence order (WfpFilters is in precedence order within each
       layer, the order FWP_FILTER_ENUM_FLAG_SORTED asks for) */
    KeAcquireSpinLock(&WfpLock, &OldIrql);
    if (WfpFindSessionLocked(engineHandle) == NULL)
    {
        Status = STATUS_INVALID_HANDLE;
    }
    else
    {
        for (Entry = WfpFilters.Flink; Entry != &WfpFilters; Entry = Entry->Flink)
        {
            Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
            if (WfpFilterSelectedLocked(Filter, &Select))
            {
                Count++;
            }
        }
        if (Count != 0)
        {
            Candidates = ExAllocatePoolWithTag(NonPagedPoolNx, Count * sizeof(PWFP_FILTER), WFP_TAG);
            if (Candidates == NULL)
            {
                Status = STATUS_INSUFFICIENT_RESOURCES;
            }
        }
    }
    if (Candidates != NULL)
    {
        Index = 0;
        for (Entry = WfpFilters.Flink; Entry != &WfpFilters && Index < Count; Entry = Entry->Flink)
        {
            Filter = CONTAINING_RECORD(Entry, WFP_FILTER, Link);
            if (WfpFilterSelectedLocked(Filter, &Select))
            {
                InterlockedIncrement(&Filter->References);
                Candidates[Index++] = Filter;
                Most = max(Most, Filter->Runtime.numFilterConditions);
            }
        }
        Count = Index;
    }
    KeReleaseSpinLock(&WfpLock, OldIrql);

    /* The template conditions, without the lock */
    if (NT_SUCCESS(Status) && Select.CondCount != 0 && Count != 0)
    {
        /* room for the conditions of any one filter (NOT_EQUAL makes two, plus WfpEnumConds' pair) */
        Select.MaxFilterConds = Most;
        Select.Scratch = ExAllocatePoolWithTag(PagedPool, (2 * (SIZE_T)Most + 2) * sizeof(WFP_ENUM_COND), WFP_TAG);
        if (Select.Scratch == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    for (Index = 0; NT_SUCCESS(Status) && Index < Count; Index++)
    {
        Examined = Index + 1;
        if (WfpFilterConditionsSelected(Candidates[Index], &Select))
        {
            /* compacted in place: the selected ones, still in precedence order */
            Candidates[Selected++] = Candidates[Index];
            if (Select.Flags & FWP_FILTER_ENUM_FLAG_BEST_TERMINATING_MATCH)
            {
                /* only the terminating filter with the highest priority */
                break;
            }
        }
        else
        {
            WfpDereferenceFilter(Candidates[Index]);
        }
    }
    /* the references of the candidates not examined, after a failure or a break */
    for (Index = Examined; Index < Count; Index++)
    {
        WfpDereferenceFilter(Candidates[Index]);
    }

    if (NT_SUCCESS(Status))
    {
        KeAcquireSpinLock(&WfpLock, &OldIrql);
        Session = WfpFindSessionLocked(engineHandle);
        if (Session == NULL)
        {
            /* closed meanwhile */
            Status = STATUS_INVALID_HANDLE;
        }
        else if ((Enum = WfpAllocateEnumLocked(Session, WFP_ENUM_FILTER, Selected)) == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            for (Index = 0; Index < Selected; Index++)
            {
                Enum->Items[Index].Id = Candidates[Index]->Runtime.filterId;
            }
            InsertTailList(&WfpEnums, &Enum->Link);
            *enumHandle = (HANDLE)(ULONG_PTR)Enum->Handle;
        }
        KeReleaseSpinLock(&WfpLock, OldIrql);
    }

    for (Index = 0; Index < Selected; Index++)
    {
        WfpDereferenceFilter(Candidates[Index]);
    }
    if (Candidates != NULL)
    {
        ExFreePoolWithTag(Candidates, WFP_TAG);
    }
    if (Select.Scratch != NULL)
    {
        ExFreePoolWithTag(Select.Scratch, WFP_TAG);
    }
    if (Select.Conds != NULL)
    {
        ExFreePoolWithTag(Select.Conds, WFP_TAG);
    }
    return Status;
}

NTSTATUS
NTAPI
FwpmFilterEnum0(
    _In_ HANDLE engineHandle,
    _In_ HANDLE enumHandle,
    _In_ UINT32 numEntriesRequested,
    _Outptr_result_buffer_(*numEntriesReturned) FWPM_FILTER0 ***entries,
    _Out_ UINT32 *numEntriesReturned)
{
    return WfpEnumNext(engineHandle, enumHandle, WFP_ENUM_FILTER, numEntriesRequested,
                       (PVOID **)entries, numEntriesReturned);
}

NTSTATUS
NTAPI
FwpmFilterDestroyEnumHandle0(
    _In_ HANDLE engineHandle,
    _Inout_ HANDLE enumHandle)
{
    return WfpEnumDestroy(engineHandle, enumHandle, WFP_ENUM_FILTER);
}
