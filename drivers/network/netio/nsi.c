/*
 * PROJECT:     NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Network store (NSI): provider registry, table access and change requests
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <ntifs.h>
#include <netiodef.h>
#define NSIKM_STORE_CALLS
#include <nsikm.h>

#ifndef NETIO_NSI_NO_RUST
/* wfp/pend-rs nsi.rs: whether a write may go to the table provider */
INT32 __cdecl netio_nsi_set_all_arguments(UCHAR ModulePresent, UCHAR KeyPresent, UINT32 KeySize,
                                          UCHAR RwPresent, UINT32 RwSize);
INT32 __cdecl netio_nsi_set_all_for_provider(UINT32 Store, UINT32 Action, UCHAR ProviderHasSetAll, UINT32 KeySize,
                                             UINT32 ProviderKeySize, UINT32 RwSize, UINT32 ProviderRwSize);
#endif

#define TAG_NSI 'tSsN'
#define TAG_NSI_TABLE 'bTsN'

typedef struct _NSI_PROVIDER
{
    LIST_ENTRY ListEntry;
    NPI_MODULEID Module;
    ULONG Table;
    NSI_PROVIDER_DISPATCH Dispatch;
    PVOID Context;
    volatile LONG References;
    BOOLEAN Deregistering;
    KEVENT Released;
    IO_CSQ Csq;
    LIST_ENTRY PendingIrps;
    KSPIN_LOCK PendingLock;
    volatile LONG Sequence;
    /* Copy of the rows in nonpaged pool, for readers above APC_LEVEL (see NsiCacheWanted) */
    BOOLEAN CacheEnabled;
    KSPIN_LOCK CacheLock;
    PVOID CacheKeys;
    PVOID CacheRw;
    PVOID CacheDynamic;
    PVOID CacheStatic;
    ULONG CacheCount;
    ULONGLONG CacheTime;
    volatile LONG CacheRefreshQueued;
    WORK_QUEUE_ITEM CacheWork;
} NSI_PROVIDER;

static LIST_ENTRY NsiProviderList;
static KSPIN_LOCK NsiProviderLock;
/* Deregistered providers are kept here for the life of the system: see NsiDeregisterProvider. */
static LIST_ENTRY NsiZombieList;
static BOOLEAN NsiReady;

static LIST_ENTRY NsiKmCallbackList;
static ERESOURCE NsiKmCallbackLock;
static volatile LONG NsiKmCallbackCount;

static IO_CSQ_INSERT_IRP NsiCsqInsertIrp;
static IO_CSQ_REMOVE_IRP NsiCsqRemoveIrp;
static IO_CSQ_PEEK_NEXT_IRP NsiCsqPeekNextIrp;
static IO_CSQ_ACQUIRE_LOCK NsiCsqAcquireLock;
static IO_CSQ_RELEASE_LOCK NsiCsqReleaseLock;
static IO_CSQ_COMPLETE_CANCELED_IRP NsiCsqCompleteCanceledIrp;

static VOID
NsiQueueKmCallbacks(
    _In_ PNSI_PROVIDER Provider,
    _In_ NSI_CHANGE_TYPE Type,
    _In_reads_bytes_opt_(KeySize) const VOID *Key,
    _In_ ULONG KeySize);

static BOOLEAN NsiCacheWanted(_In_ const NPI_MODULEID *Module, _In_ ULONG Table);
static WORKER_THREAD_ROUTINE NsiCacheRefreshWorker;
static VOID NsiCacheQueueRefresh(_In_ PNSI_PROVIDER Provider);
static VOID NsiCacheFree(_In_ PNSI_PROVIDER Provider);

VOID
NsiInitialize(VOID)
{
    InitializeListHead(&NsiProviderList);
    InitializeListHead(&NsiZombieList);
    KeInitializeSpinLock(&NsiProviderLock);
    InitializeListHead(&NsiKmCallbackList);
    ExInitializeResourceLite(&NsiKmCallbackLock);
    NsiReady = TRUE;
}

static BOOLEAN
NsiModuleEqual(
    _In_ const NPI_MODULEID *First,
    _In_ const NPI_MODULEID *Second)
{
    if (First->Type != Second->Type)
        return FALSE;
    if (First->Type == MIT_GUID)
        return RtlEqualMemory(&First->Guid, &Second->Guid, sizeof(GUID));
    if (First->Type == MIT_IF_LUID)
        return First->IfLuid.LowPart == Second->IfLuid.LowPart &&
               First->IfLuid.HighPart == Second->IfLuid.HighPart;
    return FALSE;
}

static PNSI_PROVIDER
NsiFindProviderLocked(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table)
{
    PLIST_ENTRY Entry;

    for (Entry = NsiProviderList.Flink; Entry != &NsiProviderList; Entry = Entry->Flink)
    {
        PNSI_PROVIDER Provider = CONTAINING_RECORD(Entry, NSI_PROVIDER, ListEntry);

        if (Provider->Table == Table && !Provider->Deregistering &&
            NsiModuleEqual(&Provider->Module, Module))
        {
            return Provider;
        }
    }
    return NULL;
}

static PNSI_PROVIDER
NsiReferenceProvider(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table)
{
    PNSI_PROVIDER Provider;
    KIRQL OldIrql;

    if (!NsiReady || Module == NULL)
        return NULL;
    KeAcquireSpinLock(&NsiProviderLock, &OldIrql);
    Provider = NsiFindProviderLocked(Module, Table);
    if (Provider != NULL)
        InterlockedIncrement(&Provider->References);
    KeReleaseSpinLock(&NsiProviderLock, OldIrql);
    return Provider;
}

static VOID
NsiDereferenceProvider(
    _In_ PNSI_PROVIDER Provider)
{
    if (InterlockedDecrement(&Provider->References) == 0)
        KeSetEvent(&Provider->Released, IO_NO_INCREMENT, FALSE);
}

static BOOLEAN
NsiReferenceRegisteredProvider(
    _In_ PNSI_PROVIDER Provider)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    BOOLEAN Found = FALSE;

    if (!NsiReady)
        return FALSE;
    KeAcquireSpinLock(&NsiProviderLock, &OldIrql);
    for (Entry = NsiProviderList.Flink; Entry != &NsiProviderList; Entry = Entry->Flink)
    {
        if (CONTAINING_RECORD(Entry, NSI_PROVIDER, ListEntry) != Provider)
            continue;
        if (!Provider->Deregistering)
        {
            InterlockedIncrement(&Provider->References);
            Found = TRUE;
        }
        break;
    }
    KeReleaseSpinLock(&NsiProviderLock, OldIrql);
    return Found;
}

/* A section the caller does not ask for has size 0.
   Measured on Windows 11 26100 for a single-row get: the read-write section must match the row
   exactly, and any other size is refused with the length error, a larger one as well as a smaller
   one. The dynamic and static sections take any buffer at least as large as the row, so a caller
   built against a later version still reads the table; a shorter one is refused with the same
   error. An enumeration keeps every size exact, because its rows are packed at the stride the
   caller passed in, and nothing else about it has been measured. */
static NTSTATUS
NsiCheckSizes(
    _In_ const NSI_PROVIDER *Provider,
    _In_ const NSI_ROW_SIZES *Sizes,
    _In_ BOOLEAN SingleRow)
{
    const NSI_ROW_SIZES *Own = &Provider->Dispatch.RowSizes;

    if (Sizes->Key != 0 && Sizes->Key != Own->Key)
        return STATUS_INVALID_PARAMETER;

    if (!SingleRow)
    {
        if ((Sizes->Rw != 0 && Sizes->Rw != Own->Rw) ||
            (Sizes->Dynamic != 0 && Sizes->Dynamic != Own->Dynamic) ||
            (Sizes->Static != 0 && Sizes->Static != Own->Static))
        {
            return STATUS_INVALID_PARAMETER;
        }
        return STATUS_SUCCESS;
    }

    if (Sizes->Rw != 0 && Sizes->Rw != Own->Rw)
        return STATUS_BUFFER_TOO_SMALL;
    if (Sizes->Dynamic != 0 && Sizes->Dynamic < Own->Dynamic)
        return STATUS_BUFFER_TOO_SMALL;
    if (Sizes->Static != 0 && Sizes->Static < Own->Static)
        return STATUS_BUFFER_TOO_SMALL;
    return STATUS_SUCCESS;
}

static VOID NTAPI
NsiCsqInsertIrp(
    _In_ PIO_CSQ Csq,
    _In_ PIRP Irp)
{
    PNSI_PROVIDER Provider = CONTAINING_RECORD(Csq, NSI_PROVIDER, Csq);

    InsertTailList(&Provider->PendingIrps, &Irp->Tail.Overlay.ListEntry);
}

static VOID NTAPI
NsiCsqRemoveIrp(
    _In_ PIO_CSQ Csq,
    _In_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
}

static PIRP NTAPI
NsiCsqPeekNextIrp(
    _In_ PIO_CSQ Csq,
    _In_opt_ PIRP Irp,
    _In_opt_ PVOID PeekContext)
{
    PNSI_PROVIDER Provider = CONTAINING_RECORD(Csq, NSI_PROVIDER, Csq);
    PLIST_ENTRY Entry;

    Entry = (Irp == NULL) ? Provider->PendingIrps.Flink : Irp->Tail.Overlay.ListEntry.Flink;
    for (; Entry != &Provider->PendingIrps; Entry = Entry->Flink)
    {
        PIRP Candidate = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);

        /* PeekContext is a provider-owner key: a PFILE_OBJECT (handle cleanup) or a
         * PDEVICE_OBJECT (driver unload). A file-object pointer and a device-object
         * pointer never alias, so matching either serves both callers without a tag. */
        if (PeekContext == NULL ||
            IoGetCurrentIrpStackLocation(Candidate)->FileObject == (PFILE_OBJECT)PeekContext ||
            IoGetCurrentIrpStackLocation(Candidate)->DeviceObject == (PDEVICE_OBJECT)PeekContext)
        {
            return Candidate;
        }
    }
    return NULL;
}

_IRQL_raises_(DISPATCH_LEVEL)
static VOID NTAPI
NsiCsqAcquireLock(
    _In_ PIO_CSQ Csq,
    _Out_ PKIRQL Irql)
{
    PNSI_PROVIDER Provider = CONTAINING_RECORD(Csq, NSI_PROVIDER, Csq);

    KeAcquireSpinLock(&Provider->PendingLock, Irql);
}

static VOID NTAPI
NsiCsqReleaseLock(
    _In_ PIO_CSQ Csq,
    _In_ KIRQL Irql)
{
    PNSI_PROVIDER Provider = CONTAINING_RECORD(Csq, NSI_PROVIDER, Csq);

    KeReleaseSpinLock(&Provider->PendingLock, Irql);
}

static VOID NTAPI
NsiCsqCompleteCanceledIrp(
    _In_ PIO_CSQ Csq,
    _In_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    Irp->IoStatus.Status = STATUS_CANCELLED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

/* How many change requests are queued now: a change completes these and no request queued after it */
static ULONG
NsiCountPendingIrps(
    _In_ PNSI_PROVIDER Provider)
{
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    ULONG Count = 0;

    KeAcquireSpinLock(&Provider->PendingLock, &OldIrql);
    for (Entry = Provider->PendingIrps.Flink; Entry != &Provider->PendingIrps; Entry = Entry->Flink)
        Count++;
    KeReleaseSpinLock(&Provider->PendingLock, OldIrql);
    return Count;
}

/* Completes at most Limit queued requests. A consumer that queues its next request from its
 * completion routine would otherwise be completed again by the same call, without end. */
static VOID
NsiDrainPendingIrps(
    _In_ PNSI_PROVIDER Provider,
    _In_opt_ PFILE_OBJECT FileObject,
    _In_ NTSTATUS Status,
    _In_ ULONG_PTR Information,
    _In_ ULONG Limit)
{
    PIRP Irp;

    while (Limit != 0 && (Irp = IoCsqRemoveNextIrp(&Provider->Csq, FileObject)) != NULL)
    {
        Limit--;
        Irp->IoStatus.Status = Status;
        Irp->IoStatus.Information = Information;
        IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);
    }
}

NTSTATUS
NTAPI
NsiRegisterProvider(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ const NSI_PROVIDER_DISPATCH *Dispatch,
    _In_opt_ PVOID Context,
    _Out_ PNSI_PROVIDER *Provider)
{
    PNSI_PROVIDER New;
    KIRQL OldIrql;
    NTSTATUS Status;

    *Provider = NULL;
    if (!NsiReady)
        return STATUS_DEVICE_NOT_READY;
    if (Module == NULL || Dispatch == NULL || Dispatch->Size < NSI_PROVIDER_DISPATCH_SIZE_V1 ||
        Dispatch->GetAll == NULL || (Dispatch->RowSizes.Key == 0 && Dispatch->Enumerate != NULL))
    {
        /* A table without a key has one row: it can be read, not enumerated */
        return STATUS_INVALID_PARAMETER;
    }
    New = ExAllocatePoolWithTag(NonPagedPool, sizeof(*New), TAG_NSI);
    if (New == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(New, sizeof(*New));
    New->Module = *Module;
    New->Table = Table;
    /* A provider built before SetAll existed passes a shorter dispatch */
    RtlCopyMemory(&New->Dispatch, Dispatch, min(Dispatch->Size, (ULONG)sizeof(New->Dispatch)));
    New->Context = Context;
    New->References = 1;
    KeInitializeEvent(&New->Released, NotificationEvent, FALSE);
    InitializeListHead(&New->PendingIrps);
    KeInitializeSpinLock(&New->PendingLock);
    New->Sequence = 0;
    KeInitializeSpinLock(&New->CacheLock);
    ExInitializeWorkItem(&New->CacheWork, NsiCacheRefreshWorker, New);
    New->CacheEnabled = Dispatch->Enumerate != NULL && NsiCacheWanted(Module, Table);
    Status = IoCsqInitialize(&New->Csq, NsiCsqInsertIrp, NsiCsqRemoveIrp, NsiCsqPeekNextIrp,
                             NsiCsqAcquireLock, NsiCsqReleaseLock, NsiCsqCompleteCanceledIrp);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(New, TAG_NSI);
        return Status;
    }

    KeAcquireSpinLock(&NsiProviderLock, &OldIrql);
    if (NsiFindProviderLocked(Module, Table) != NULL)
    {
        KeReleaseSpinLock(&NsiProviderLock, OldIrql);
        ExFreePoolWithTag(New, TAG_NSI);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    InsertTailList(&NsiProviderList, &New->ListEntry);
    KeReleaseSpinLock(&NsiProviderLock, OldIrql);

    *Provider = New;
    NsiCacheQueueRefresh(New);
    return STATUS_SUCCESS;
}

VOID
NTAPI
NsiDeregisterProvider(
    _In_ PNSI_PROVIDER Provider)
{
    KIRQL OldIrql;

    PAGED_CODE();

    KeAcquireSpinLock(&NsiProviderLock, &OldIrql);
    Provider->Deregistering = TRUE;
    RemoveEntryList(&Provider->ListEntry);
    KeReleaseSpinLock(&NsiProviderLock, OldIrql);

    NsiDereferenceProvider(Provider);
    KeWaitForSingleObject(&Provider->Released, Executive, KernelMode, FALSE, NULL);
    NsiDrainPendingIrps(Provider, NULL, STATUS_CANCELLED, 0, MAXULONG);
    /* A queued refresh holds a reference, so none is left once Released is set */
    NsiCacheFree(Provider);

    /* Do not free the provider. The CSQ library contract is that the queue object
     * outlives every IRP ever queued on it: a cancel routine reaches the embedded Csq
     * through the IRP and calls our lock and completion callbacks after it released
     * the cancel spin lock, and it holds no reference on the provider. So the provider
     * must stay valid until the last such call returns. It is kept on a list for the
     * life of the system; providers register their tables once per boot. */
    KeAcquireSpinLock(&NsiProviderLock, &OldIrql);
    InsertTailList(&NsiZombieList, &Provider->ListEntry);
    KeReleaseSpinLock(&NsiProviderLock, OldIrql);
}

VOID
NTAPI
NsiNotifyChange(
    _In_ PNSI_PROVIDER Provider,
    _In_ NSI_CHANGE_TYPE Type,
    _In_reads_bytes_opt_(KeySize) const VOID *Key,
    _In_ ULONG KeySize)
{
    if (!NsiReferenceRegisteredProvider(Provider))
        return;
    /* The completion is the news; Information carries the table's change sequence, which starts at 1 */
    NsiDrainPendingIrps(Provider, NULL, STATUS_SUCCESS,
                        (ULONG_PTR)InterlockedIncrement(&Provider->Sequence),
                        NsiCountPendingIrps(Provider));
    NsiQueueKmCallbacks(Provider, Type, Key, KeySize);
    NsiCacheQueueRefresh(Provider);
    NsiDereferenceProvider(Provider);
}

NTSTATUS
NTAPI
NsiRequestChangeNotificationKm(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ PIRP Irp)
{
    PNSI_PROVIDER Provider = NsiReferenceProvider(Module, Table);

    if (Provider == NULL)
        return STATUS_NOT_FOUND;
    if (Provider->Dispatch.Flags & NSI_PROVIDER_FLAG_NO_CHANGE_NOTIFICATION)
    {
        NsiDereferenceProvider(Provider);
        return STATUS_INVALID_PARAMETER;
    }
    IoMarkIrpPending(Irp);
    IoCsqInsertIrp(&Provider->Csq, Irp, NULL);
    NsiDereferenceProvider(Provider);
    return STATUS_PENDING;
}

/* Cancel every queued change-notification IRP whose owner matches Owner: a
 * PFILE_OBJECT (handle cleanup) or a PDEVICE_OBJECT (driver unload). Removal is
 * cancel-safe via IoCsqRemoveNextIrp; the IRPs are completed only after both the
 * provider and the queue locks are dropped, so a caller completion routine cannot
 * re-enter NSI under NsiProviderLock. */
static VOID
NsiCancelChangeNotificationsByOwner(
    _In_opt_ PVOID Owner)
{
    LIST_ENTRY Cancelled;
    PLIST_ENTRY Entry;
    PIRP Irp;
    KIRQL OldIrql;

    if (!NsiReady)
        return;
    InitializeListHead(&Cancelled);
    KeAcquireSpinLock(&NsiProviderLock, &OldIrql);
    for (Entry = NsiProviderList.Flink; Entry != &NsiProviderList; Entry = Entry->Flink)
    {
        PNSI_PROVIDER Provider = CONTAINING_RECORD(Entry, NSI_PROVIDER, ListEntry);

        while ((Irp = IoCsqRemoveNextIrp(&Provider->Csq, Owner)) != NULL)
            InsertTailList(&Cancelled, &Irp->Tail.Overlay.ListEntry);
    }
    KeReleaseSpinLock(&NsiProviderLock, OldIrql);

    while (!IsListEmpty(&Cancelled))
    {
        Entry = RemoveHeadList(&Cancelled);
        Irp = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);
        Irp->IoStatus.Status = STATUS_CANCELLED;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }
}

VOID
NTAPI
NsiCancelChangeNotificationsKm(
    _In_ PFILE_OBJECT FileObject)
{
    NsiCancelChangeNotificationsByOwner(FileObject);
}

/* Lets nsiproxy drain its own queued notification IRPs by device object on unload,
 * before IoDeleteDevice, without a per-IRP completion routine (a top-level pended IRP
 * has no stack location for one). The store owns and completes these IRPs. */
VOID
NTAPI
NsiCancelChangeNotificationsByDeviceKm(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    NsiCancelChangeNotificationsByOwner(DeviceObject);
}

NTSTATUS
NTAPI
NsiQueryTableSizesKm(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _Out_ PNSI_ROW_SIZES Sizes)
{
    PNSI_PROVIDER Provider = NsiReferenceProvider(Module, Table);

    RtlZeroMemory(Sizes, sizeof(*Sizes));
    if (Provider == NULL)
        return STATUS_NOT_FOUND;
    *Sizes = Provider->Dispatch.RowSizes;
    NsiDereferenceProvider(Provider);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NsiEnumerateAllParametersKm(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ const NSI_ROW_SIZES *Sizes,
    _Inout_ PNSI_ENUMERATE_REQUEST Request)
{
    PNSI_PROVIDER Provider = NsiReferenceProvider(Module, Table);
    NTSTATUS Status;

    if (Provider == NULL)
        return STATUS_NOT_FOUND;
    Status = NsiCheckSizes(Provider, Sizes, FALSE);
    if (NT_SUCCESS(Status))
    {
        if (Provider->Dispatch.Enumerate == NULL)
            Status = STATUS_NOT_SUPPORTED;
        else
            Status = Provider->Dispatch.Enumerate(Provider->Context, Request);
    }
    NsiDereferenceProvider(Provider);
    return Status;
}

NTSTATUS
NTAPI
NsiGetAllParametersKm(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ const NSI_ROW_SIZES *Sizes,
    _In_ ULONG FirstArg,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _Out_writes_bytes_opt_(Sizes->Rw) PVOID Rw,
    _Out_writes_bytes_opt_(Sizes->Dynamic) PVOID Dynamic,
    _Out_writes_bytes_opt_(Sizes->Static) PVOID Static)
{
    PNSI_PROVIDER Provider = NsiReferenceProvider(Module, Table);
    NTSTATUS Status;

    if (Provider == NULL)
        return STATUS_NOT_FOUND;
    Status = NsiCheckSizes(Provider, Sizes, TRUE);
    if (NT_SUCCESS(Status) && KeySize != Provider->Dispatch.RowSizes.Key)
        Status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(Status))
    {
        Status = Provider->Dispatch.GetAll(Provider->Context, FirstArg, Key, KeySize,
                                           Sizes->Rw ? Rw : NULL,
                                           Sizes->Dynamic ? Dynamic : NULL,
                                           Sizes->Static ? Static : NULL);
    }
    NsiDereferenceProvider(Provider);
    return Status;
}

/* A table that does not serve a section does not refuse it the same way in
 * every table. Measurement on Windows 11 26100 has the NDIS compartment table
 * answering STATUS_NOT_SUPPORTED for its dynamic and static sections, while the
 * interface tables answer STATUS_INVALID_PARAMETER for a section they lack. So
 * the status belongs to the table, and a provider that says nothing keeps the
 * one the framework used before this field existed. */
static NTSTATUS
NsiAbsentSectionStatus(
    _In_ const NSI_PROVIDER *Provider)
{
    if (Provider->Dispatch.AbsentSectionStatus != STATUS_SUCCESS)
        return Provider->Dispatch.AbsentSectionStatus;
    return STATUS_INVALID_PARAMETER;
}

static NTSTATUS
NsiGetParameterFromRow(
    _In_ PNSI_PROVIDER Provider,
    _In_ ULONG FirstArg,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _In_ ULONG ParamType,
    _In_ ULONG DataOffset,
    _Out_writes_bytes_(DataSize) PVOID Data,
    _In_ ULONG DataSize)
{
    const NSI_ROW_SIZES *Own = &Provider->Dispatch.RowSizes;
    ULONG SectionSize;
    PVOID Row;
    NTSTATUS Status;

    switch (ParamType)
    {
        case NSI_PARAM_RW: SectionSize = Own->Rw; break;
        case NSI_PARAM_DYNAMIC: SectionSize = Own->Dynamic; break;
        case NSI_PARAM_STATIC: SectionSize = Own->Static; break;
        default: return STATUS_INVALID_PARAMETER;
    }
    if (SectionSize == 0)
        return NsiAbsentSectionStatus(Provider);
    if (DataOffset > SectionSize || DataSize > SectionSize - DataOffset)
        return STATUS_INVALID_PARAMETER;
    Row = ExAllocatePoolWithTag(NonPagedPool, SectionSize, TAG_NSI);
    if (Row == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Row, SectionSize);
    Status = Provider->Dispatch.GetAll(Provider->Context, FirstArg, Key, KeySize,
                                       ParamType == NSI_PARAM_RW ? Row : NULL,
                                       ParamType == NSI_PARAM_DYNAMIC ? Row : NULL,
                                       ParamType == NSI_PARAM_STATIC ? Row : NULL);
    if (NT_SUCCESS(Status))
        RtlCopyMemory(Data, (PUCHAR)Row + DataOffset, DataSize);
    ExFreePoolWithTag(Row, TAG_NSI);
    return Status;
}

NTSTATUS
NTAPI
NsiGetParameterKm(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ ULONG FirstArg,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _In_ ULONG ParamType,
    _In_ ULONG DataOffset,
    _Out_writes_bytes_(DataSize) PVOID Data,
    _In_ ULONG DataSize)
{
    PNSI_PROVIDER Provider = NsiReferenceProvider(Module, Table);
    NTSTATUS Status;

    if (Provider == NULL)
        return STATUS_NOT_FOUND;
    if (KeySize != Provider->Dispatch.RowSizes.Key)
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else if (Provider->Dispatch.GetParameter != NULL)
    {
        Status = Provider->Dispatch.GetParameter(Provider->Context, FirstArg, Key, KeySize,
                                                 ParamType, DataOffset, Data, DataSize);
    }
    else
    {
        Status = NsiGetParameterFromRow(Provider, FirstArg, Key, KeySize,
                                        ParamType, DataOffset, Data, DataSize);
    }
    NsiDereferenceProvider(Provider);
    return Status;
}

/* ---- Row cache for readers above APC_LEVEL ----
 * Drivers written for Windows also read the store at DISPATCH_LEVEL, for
 * instance under their own spin lock: rspndr.sys reads the IPv4 interface
 * table that way. The providers behind the store read their rows from pageable
 * code, so they cannot be called there. For the interface tables the store
 * keeps a copy of every row in nonpaged pool and answers such readers from it.
 * The copy is read again at PASSIVE_LEVEL when the provider was registered,
 * whenever it reports a change, and after a raised-IRQL read finds it older
 * than NSI_CACHE_MAX_AGE, so counters in the dynamic section stay recent.
 * A table that changes only its counters, without NsiNotifyChange, is
 * therefore at most one raised read behind: that read gets the old copy and
 * queues the refresh the next one sees.
 * The first copy is taken by a work item queued at registration, so a
 * provider must answer reads once NsiRegisterProvider returns, as it must
 * for any PASSIVE_LEVEL reader. Until that copy exists, raised reads fail
 * with STATUS_DEVICE_NOT_READY rather than reporting the row as missing.
 * Other tables still fail with STATUS_NOT_SUPPORTED above APC_LEVEL. */

#define NSI_CACHE_STORE      1                 /* the active store */
#define NSI_CACHE_MAX_AGE    (10 * 1000 * 1000) /* 1 s in 100 ns units */
#define NSI_TABLE_NDIS_IFINFO      0
#define NSI_TABLE_NDIS_INDEX_LUID  2
#define NSI_TABLE_IP_INTERFACE     7

static BOOLEAN
NsiCacheWanted(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table)
{
    if (NsiModuleEqual(Module, &NPI_MS_NDIS_MODULEID))
        return Table == NSI_TABLE_NDIS_IFINFO || Table == NSI_TABLE_NDIS_INDEX_LUID;
    if (NsiModuleEqual(Module, &NPI_MS_IPV4_MODULEID) || NsiModuleEqual(Module, &NPI_MS_IPV6_MODULEID))
        return Table == NSI_TABLE_IP_INTERFACE;
    return FALSE;
}

static VOID
NsiCacheQueueRefresh(
    _In_ PNSI_PROVIDER Provider)
{
    if (!Provider->CacheEnabled)
        return;
    if (InterlockedCompareExchange(&Provider->CacheRefreshQueued, 1, 0) != 0)
        return;
    /* the work item owns a reference until it ran */
    if (!NsiReferenceRegisteredProvider(Provider))
    {
        InterlockedExchange(&Provider->CacheRefreshQueued, 0);
        return;
    }
    ExQueueWorkItem(&Provider->CacheWork, DelayedWorkQueue);
}

static VOID
NTAPI
NsiCacheRefreshWorker(
    _In_ PVOID Parameter)
{
    PNSI_PROVIDER Provider = Parameter;
    const NSI_ROW_SIZES *Own = &Provider->Dispatch.RowSizes;
    PVOID New[4] = { NULL, NULL, NULL, NULL };
    PVOID Old[4];
    ULONG Count = 0;
    KIRQL OldIrql;
    NTSTATUS Status;

    /* a change reported while this runs queues another pass */
    InterlockedExchange(&Provider->CacheRefreshQueued, 0);

    Status = NsiAllocateAndGetTable(NSI_CACHE_STORE, &Provider->Module, Provider->Table,
                                    &New[0], Own->Key,
                                    Own->Rw ? &New[1] : NULL, Own->Rw,
                                    Own->Dynamic ? &New[2] : NULL, Own->Dynamic,
                                    Own->Static ? &New[3] : NULL, Own->Static,
                                    &Count, 0);
    if (NT_SUCCESS(Status))
    {
        KeAcquireSpinLock(&Provider->CacheLock, &OldIrql);
        Old[0] = Provider->CacheKeys;
        Old[1] = Provider->CacheRw;
        Old[2] = Provider->CacheDynamic;
        Old[3] = Provider->CacheStatic;
        Provider->CacheKeys = New[0];
        Provider->CacheRw = New[1];
        Provider->CacheDynamic = New[2];
        Provider->CacheStatic = New[3];
        Provider->CacheCount = Count;
        Provider->CacheTime = KeQueryInterruptTime();
        KeReleaseSpinLock(&Provider->CacheLock, OldIrql);
        NsiFreeTable(Old[0], Old[1], Old[2], Old[3]);
    }
    NsiDereferenceProvider(Provider);
}

static VOID
NsiCacheFree(
    _In_ PNSI_PROVIDER Provider)
{
    NsiFreeTable(Provider->CacheKeys, Provider->CacheRw, Provider->CacheDynamic, Provider->CacheStatic);
    Provider->CacheKeys = Provider->CacheRw = Provider->CacheDynamic = Provider->CacheStatic = NULL;
    Provider->CacheCount = 0;
    Provider->CacheEnabled = FALSE;
}

/* Copy one row's sections out of the cache. Rw/Dynamic/Static are NULL for
 * sections not asked for; RwOffset etc. select a parameter inside a section. */
static NTSTATUS
NsiCacheRead(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ ULONG Store,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _In_ ULONG ParamType,
    _In_ ULONG DataOffset,
    _Out_writes_bytes_opt_(DataSize) PVOID Data,
    _In_ ULONG DataSize,
    _In_opt_ const NSI_ROW_SIZES *Sizes,
    _Out_writes_bytes_opt_(Sizes->Rw) PVOID Rw,
    _Out_writes_bytes_opt_(Sizes->Dynamic) PVOID Dynamic,
    _Out_writes_bytes_opt_(Sizes->Static) PVOID Static)
{
    PNSI_PROVIDER Provider = NsiReferenceProvider(Module, Table);
    const NSI_ROW_SIZES *Own;
    ULONG i, SectionSize = 0;
    KIRQL OldIrql;
    BOOLEAN Stale;
    NTSTATUS Status;

    if (Provider == NULL)
        return STATUS_NOT_FOUND;
    Own = &Provider->Dispatch.RowSizes;
    if (!Provider->CacheEnabled || Store != NSI_CACHE_STORE)
    {
        NsiDereferenceProvider(Provider);
        return STATUS_NOT_SUPPORTED;
    }
    if (KeySize != Own->Key || KeySize == 0)
    {
        NsiDereferenceProvider(Provider);
        return STATUS_INVALID_PARAMETER;
    }
    if (Sizes != NULL)
    {
        Status = NsiCheckSizes(Provider, Sizes, TRUE);
        if (!NT_SUCCESS(Status))
        {
            NsiDereferenceProvider(Provider);
            return Status;
        }
    }
    else
    {
        switch (ParamType)
        {
            case NSI_PARAM_RW: SectionSize = Own->Rw; break;
            case NSI_PARAM_DYNAMIC: SectionSize = Own->Dynamic; break;
            case NSI_PARAM_STATIC: SectionSize = Own->Static; break;
            default:
                NsiDereferenceProvider(Provider);
                return STATUS_INVALID_PARAMETER;
        }
        if (SectionSize == 0)
        {
            Status = NsiAbsentSectionStatus(Provider);
            NsiDereferenceProvider(Provider);
            return Status;
        }
        if (DataOffset > SectionSize || DataSize > SectionSize - DataOffset)
        {
            NsiDereferenceProvider(Provider);
            return STATUS_INVALID_PARAMETER;
        }
    }

    KeAcquireSpinLock(&Provider->CacheLock, &OldIrql);
    Status = Provider->CacheTime == 0 ? STATUS_DEVICE_NOT_READY : STATUS_NOT_FOUND;
    for (i = 0; Provider->CacheTime != 0 && i < Provider->CacheCount; i++)
    {
        if (RtlCompareMemory((PUCHAR)Provider->CacheKeys + (SIZE_T)i * Own->Key, Key, KeySize) != KeySize)
            continue;
        if (Sizes == NULL)
        {
            PVOID Section = ParamType == NSI_PARAM_RW ? Provider->CacheRw :
                            ParamType == NSI_PARAM_DYNAMIC ? Provider->CacheDynamic : Provider->CacheStatic;
            RtlCopyMemory(Data, (PUCHAR)Section + (SIZE_T)i * SectionSize + DataOffset, DataSize);
        }
        else
        {
            if (Rw != NULL && Sizes->Rw)
                RtlCopyMemory(Rw, (PUCHAR)Provider->CacheRw + (SIZE_T)i * Own->Rw, Own->Rw);
            if (Dynamic != NULL && Sizes->Dynamic)
                RtlCopyMemory(Dynamic, (PUCHAR)Provider->CacheDynamic + (SIZE_T)i * Own->Dynamic, Own->Dynamic);
            if (Static != NULL && Sizes->Static)
                RtlCopyMemory(Static, (PUCHAR)Provider->CacheStatic + (SIZE_T)i * Own->Static, Own->Static);
        }
        Status = STATUS_SUCCESS;
        break;
    }
    Stale = KeQueryInterruptTime() - Provider->CacheTime > NSI_CACHE_MAX_AGE;
    KeReleaseSpinLock(&Provider->CacheLock, OldIrql);

    if (Stale)
        NsiCacheQueueRefresh(Provider);
    NsiDereferenceProvider(Provider);
    return Status;
}

/* ---- Store calls imported by other drivers ---- */

static BOOLEAN
NsiProvidersReachable(VOID)
{
    return KeGetCurrentIrql() <= APC_LEVEL;
}

NTSTATUS
NTAPI
NsiGetParameter(
    _In_ ULONG Store,
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _In_ ULONG ParamType,
    _Out_writes_bytes_(DataSize) PVOID Data,
    _In_ ULONG DataSize,
    _In_ ULONG DataOffset)
{
    if (Module == NULL || Data == NULL || (Key == NULL && KeySize != 0))
        return STATUS_INVALID_PARAMETER;
    if (!NsiProvidersReachable())
        return NsiCacheRead(Module, Table, Store, Key, KeySize, ParamType, DataOffset, Data, DataSize,
                            NULL, NULL, NULL, NULL);
    return NsiGetParameterKm(Module, Table, Store, Key, KeySize, ParamType, DataOffset, Data, DataSize);
}

NTSTATUS
NTAPI
NsiGetAllParameters(
    _In_ ULONG Store,
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _Out_writes_bytes_opt_(RwSize) PVOID Rw,
    _In_ ULONG RwSize,
    _Out_writes_bytes_opt_(DynamicSize) PVOID Dynamic,
    _In_ ULONG DynamicSize,
    _Out_writes_bytes_opt_(StaticSize) PVOID Static,
    _In_ ULONG StaticSize)
{
    NSI_ROW_SIZES Sizes;

    if (Module == NULL || (Key == NULL && KeySize != 0))
        return STATUS_INVALID_PARAMETER;
    /* A section is asked for when both its buffer and its size are given */
    Sizes.Key = KeySize;
    Sizes.Rw = Rw != NULL ? RwSize : 0;
    Sizes.Dynamic = Dynamic != NULL ? DynamicSize : 0;
    Sizes.Static = Static != NULL ? StaticSize : 0;
    if (!NsiProvidersReachable())
        return NsiCacheRead(Module, Table, Store, Key, KeySize, 0, 0, NULL, 0, &Sizes, Rw, Dynamic, Static);
    return NsiGetAllParametersKm(Module, Table, &Sizes, Store, Key, KeySize, Rw, Dynamic, Static);
}

NTSTATUS
NTAPI
NsiSetAllParameters(
    _In_ ULONG Store,
    _In_ ULONG Action,
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _In_reads_bytes_(RwSize) const VOID *Rw,
    _In_ ULONG RwSize)
{
#ifdef NETIO_NSI_NO_RUST
    /* The decisions below live in the pend crate; a build without it has no write path */
    UNREFERENCED_PARAMETER(Store);
    UNREFERENCED_PARAMETER(Action);
    UNREFERENCED_PARAMETER(Key);
    UNREFERENCED_PARAMETER(KeySize);
    UNREFERENCED_PARAMETER(Rw);
    UNREFERENCED_PARAMETER(RwSize);
    if (Module == NULL)
        return STATUS_INVALID_PARAMETER;
    {
        /* A known table is read-only; an unknown one is still not found */
        PNSI_PROVIDER Known = NsiReferenceProvider(Module, Table);

        if (Known == NULL)
            return STATUS_NOT_FOUND;
        NsiDereferenceProvider(Known);
    }
    return STATUS_NOT_SUPPORTED;
#else
    PNSI_PROVIDER Provider;
    const NSI_ROW_SIZES *Own;
    NTSTATUS Status;

    Status = netio_nsi_set_all_arguments(Module != NULL, Key != NULL, KeySize, Rw != NULL, RwSize);
    if (!NT_SUCCESS(Status))
        return Status;
    /* Providers apply a write through their own configuration paths, which may page */
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    Provider = NsiReferenceProvider(Module, Table);
    if (Provider == NULL)
        return STATUS_NOT_FOUND;
    Own = &Provider->Dispatch.RowSizes;
    /* Only the active store exists; a table without SetAll is read-only */
    Status = netio_nsi_set_all_for_provider(Store, Action, Provider->Dispatch.SetAll != NULL, KeySize, Own->Key,
                                            RwSize, Own->Rw);
    if (NT_SUCCESS(Status))
        Status = Provider->Dispatch.SetAll(Provider->Context, Action, Key, KeySize, Rw, RwSize);
    NsiDereferenceProvider(Provider);
    return Status;
#endif
}

VOID
NTAPI
NsiFreeTable(
    _In_opt_ PVOID Keys,
    _In_opt_ PVOID Rw,
    _In_opt_ PVOID Dynamic,
    _In_opt_ PVOID Static)
{
    if (Keys != NULL)
        ExFreePoolWithTag(Keys, TAG_NSI_TABLE);
    if (Rw != NULL)
        ExFreePoolWithTag(Rw, TAG_NSI_TABLE);
    if (Dynamic != NULL)
        ExFreePoolWithTag(Dynamic, TAG_NSI_TABLE);
    if (Static != NULL)
        ExFreePoolWithTag(Static, TAG_NSI_TABLE);
}

static NTSTATUS
NsiAllocateSection(
    _In_ PVOID *Out,
    _In_ ULONG RowSize,
    _In_ ULONG Rows,
    _Outptr_result_maybenull_ PVOID *Section)
{
    SIZE_T Bytes;

    *Section = NULL;
    if (Out == NULL || RowSize == 0)
        return STATUS_SUCCESS;
    Bytes = (SIZE_T)RowSize * Rows;
    if (Bytes == 0)
        return STATUS_SUCCESS;
    *Section = ExAllocatePoolWithTag(NonPagedPool, Bytes, TAG_NSI_TABLE);
    if (*Section == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(*Section, Bytes);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NsiAllocateAndGetTable(
    _In_ ULONG Store,
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _Outptr_opt_result_maybenull_ PVOID *Keys,
    _In_ ULONG KeySize,
    _Outptr_opt_result_maybenull_ PVOID *Rw,
    _In_ ULONG RwSize,
    _Outptr_opt_result_maybenull_ PVOID *Dynamic,
    _In_ ULONG DynamicSize,
    _Outptr_opt_result_maybenull_ PVOID *Static,
    _In_ ULONG StaticSize,
    _Out_ PULONG Count,
    _In_ ULONG Flags)
{
    NSI_ENUMERATE_REQUEST Request;
    NSI_ROW_SIZES Sizes;
    PVOID Section[4];
    ULONG Rows, Attempt;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(Flags);

    if (Keys != NULL) *Keys = NULL;
    if (Rw != NULL) *Rw = NULL;
    if (Dynamic != NULL) *Dynamic = NULL;
    if (Static != NULL) *Static = NULL;
    if (Count == NULL || Module == NULL)
        return STATUS_INVALID_PARAMETER;
    *Count = 0;
    if (!NsiProvidersReachable())
        return STATUS_NOT_SUPPORTED;

    Sizes.Key = Keys != NULL ? KeySize : 0;
    Sizes.Rw = Rw != NULL ? RwSize : 0;
    Sizes.Dynamic = Dynamic != NULL ? DynamicSize : 0;
    Sizes.Static = Static != NULL ? StaticSize : 0;

    /* Size the table, then read it. Rows can appear between the two calls,
     * so read with some slack and retry a few times if it still grew. */
    for (Attempt = 0; Attempt < 4; Attempt++)
    {
        RtlZeroMemory(&Request, sizeof(Request));
        Request.FirstArg = Store;
        Status = NsiEnumerateAllParametersKm(Module, Table, &Sizes, &Request);
        if (Status != STATUS_SUCCESS && Status != STATUS_BUFFER_OVERFLOW)
            return Status;
        if (Request.Count == 0)
            return STATUS_SUCCESS;
        if (Request.Count > MAXULONG - 16)
            return STATUS_INSUFFICIENT_RESOURCES;
        Rows = Request.Count + 16;

        RtlZeroMemory(Section, sizeof(Section));
        Status = NsiAllocateSection(Keys, Sizes.Key, Rows, &Section[0]);
        if (NT_SUCCESS(Status))
            Status = NsiAllocateSection(Rw, Sizes.Rw, Rows, &Section[1]);
        if (NT_SUCCESS(Status))
            Status = NsiAllocateSection(Dynamic, Sizes.Dynamic, Rows, &Section[2]);
        if (NT_SUCCESS(Status))
            Status = NsiAllocateSection(Static, Sizes.Static, Rows, &Section[3]);
        if (!NT_SUCCESS(Status))
        {
            NsiFreeTable(Section[0], Section[1], Section[2], Section[3]);
            return Status;
        }

        RtlZeroMemory(&Request, sizeof(Request));
        Request.FirstArg = Store;
        Request.KeyData = Section[0];
        Request.RwData = Section[1];
        Request.DynamicData = Section[2];
        Request.StaticData = Section[3];
        Request.Count = Rows;
        Status = NsiEnumerateAllParametersKm(Module, Table, &Sizes, &Request);
        if (Status == STATUS_SUCCESS && Request.Count <= Rows)
        {
            if (Request.Count == 0)
            {
                NsiFreeTable(Section[0], Section[1], Section[2], Section[3]);
                return STATUS_SUCCESS;
            }
            if (Keys != NULL) *Keys = Section[0];
            if (Rw != NULL) *Rw = Section[1];
            if (Dynamic != NULL) *Dynamic = Section[2];
            if (Static != NULL) *Static = Section[3];
            *Count = Request.Count;
            return STATUS_SUCCESS;
        }
        NsiFreeTable(Section[0], Section[1], Section[2], Section[3]);
        if (Status != STATUS_BUFFER_OVERFLOW && Status != STATUS_SUCCESS)
            return Status;
    }
    return STATUS_BUFFER_OVERFLOW;
}

/* ---- Change callbacks for kernel callers ----
 * A callback runs at PASSIVE_LEVEL with the registration list held shared,
 * so a callback must not deregister itself. Deregistration takes the list
 * exclusively, which waits for running callbacks to return. */

typedef struct _NSI_KM_CALLBACK
{
    LIST_ENTRY ListEntry;
    NPI_MODULEID Module;
    ULONG Table;
    PNSI_CHANGE_CALLBACK Callback;
    PVOID Context;
} NSI_KM_CALLBACK, *PNSI_KM_CALLBACK;

typedef struct _NSI_KM_EVENT
{
    WORK_QUEUE_ITEM Work;
    NPI_MODULEID Module;
    ULONG Table;
    ULONG Type;
    ULONG KeySize;
    UCHAR Key[ANYSIZE_ARRAY];
} NSI_KM_EVENT, *PNSI_KM_EVENT;

static ULONG
NsiMibNotificationType(
    _In_ NSI_CHANGE_TYPE Type)
{
    switch (Type)
    {
        case NsiChangeAdd: return 1;    /* MibAddInstance */
        case NsiChangeDelete: return 2; /* MibDeleteInstance */
        default: return 0;              /* MibParameterNotification */
    }
}

static VOID
NsiCallKmCallbacks(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ ULONG Type,
    _In_reads_bytes_opt_(KeySize) const VOID *Key,
    _In_ ULONG KeySize)
{
    NSI_CHANGE_KEY ChangeKey;
    NSI_CHANGE_PARAMETER Parameter;
    PLIST_ENTRY Entry;

    PAGED_CODE();

    ChangeKey.Key = (PVOID)Key;
    ChangeKey.KeyLength = Key != NULL ? KeySize : 0;
    RtlZeroMemory(&Parameter, sizeof(Parameter));
    Parameter.ParameterOffset = NSI_CHANGE_WHOLE_ROW;

    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&NsiKmCallbackLock, TRUE);
    for (Entry = NsiKmCallbackList.Flink; Entry != &NsiKmCallbackList; Entry = Entry->Flink)
    {
        PNSI_KM_CALLBACK Registration = CONTAINING_RECORD(Entry, NSI_KM_CALLBACK, ListEntry);

        if (Registration->Table == Table && NsiModuleEqual(&Registration->Module, Module))
            Registration->Callback(Registration->Context, &ChangeKey, &Parameter, Type);
    }
    ExReleaseResourceLite(&NsiKmCallbackLock);
    KeLeaveCriticalRegion();
}

static VOID NTAPI
NsiKmEventWorker(
    _In_ PVOID Parameter)
{
    PNSI_KM_EVENT Event = Parameter;

    NsiCallKmCallbacks(&Event->Module, Event->Table, Event->Type,
                       Event->KeySize != 0 ? Event->Key : NULL, Event->KeySize);
    ExFreePoolWithTag(Event, TAG_NSI);
}

/* Called by NsiNotifyChange at IRQL <= DISPATCH_LEVEL */
static VOID
NsiQueueKmCallbacks(
    _In_ PNSI_PROVIDER Provider,
    _In_ NSI_CHANGE_TYPE Type,
    _In_reads_bytes_opt_(KeySize) const VOID *Key,
    _In_ ULONG KeySize)
{
    PNSI_KM_EVENT Event;

    if (NsiKmCallbackCount == 0)
        return;
    if (Key == NULL || KeySize > 256)
        KeySize = 0;
    Event = ExAllocatePoolWithTag(NonPagedPool, FIELD_OFFSET(NSI_KM_EVENT, Key) + max(KeySize, 1), TAG_NSI);
    if (Event == NULL)
        return;
    Event->Module = Provider->Module;
    Event->Table = Provider->Table;
    Event->Type = NsiMibNotificationType(Type);
    Event->KeySize = KeySize;
    if (KeySize != 0)
        RtlCopyMemory(Event->Key, Key, KeySize);
    /* Always through a work item: the provider may hold its own locks here */
    ExInitializeWorkItem(&Event->Work, NsiKmEventWorker, Event);
    ExQueueWorkItem(&Event->Work, DelayedWorkQueue);
}

NTSTATUS
NTAPI
NsiRegisterChangeNotification(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ PNSI_CHANGE_CALLBACK Callback,
    _In_ BOOLEAN InitialNotification,
    _In_opt_ PVOID Context,
    _Out_ PHANDLE Handle)
{
    PNSI_KM_CALLBACK Registration;
    NSI_CHANGE_KEY NoKey;
    NSI_CHANGE_PARAMETER Parameter;

    PAGED_CODE();

    if (Handle == NULL)
        return STATUS_INVALID_PARAMETER;
    *Handle = NULL;
    if (Module == NULL || Callback == NULL)
        return STATUS_INVALID_PARAMETER;
    if (!NsiReady)
        return STATUS_DEVICE_NOT_READY;
    Registration = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Registration), TAG_NSI);
    if (Registration == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Registration->Module = *Module;
    Registration->Table = Table;
    Registration->Callback = Callback;
    Registration->Context = Context;

    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&NsiKmCallbackLock, TRUE);
    InsertTailList(&NsiKmCallbackList, &Registration->ListEntry);
    InterlockedIncrement(&NsiKmCallbackCount);
    ExReleaseResourceLite(&NsiKmCallbackLock);
    KeLeaveCriticalRegion();

    *Handle = (HANDLE)Registration;
    if (InitialNotification)
    {
        NoKey.Key = NULL;
        NoKey.KeyLength = 0;
        RtlZeroMemory(&Parameter, sizeof(Parameter));
        Parameter.ParameterOffset = NSI_CHANGE_WHOLE_ROW;
        Callback(Context, &NoKey, &Parameter, 3 /* MibInitialNotification */);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NsiDeregisterChangeNotification(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ HANDLE Handle)
{
    PLIST_ENTRY Entry;
    PNSI_KM_CALLBACK Found = NULL;

    PAGED_CODE();
    UNREFERENCED_PARAMETER(Module);
    UNREFERENCED_PARAMETER(Table);

    if (Handle == NULL || !NsiReady)
        return STATUS_INVALID_PARAMETER;
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&NsiKmCallbackLock, TRUE);
    for (Entry = NsiKmCallbackList.Flink; Entry != &NsiKmCallbackList; Entry = Entry->Flink)
    {
        if (Entry == &((PNSI_KM_CALLBACK)Handle)->ListEntry)
        {
            Found = (PNSI_KM_CALLBACK)Handle;
            RemoveEntryList(&Found->ListEntry);
            InterlockedDecrement(&NsiKmCallbackCount);
            break;
        }
    }
    ExReleaseResourceLite(&NsiKmCallbackLock);
    KeLeaveCriticalRegion();
    if (Found == NULL)
        return STATUS_NOT_FOUND;
    /* Callbacks run with the list held shared, so none is running now and
     * a queued event will not find this registration */
    ExFreePoolWithTag(Found, TAG_NSI);
    return STATUS_SUCCESS;
}
