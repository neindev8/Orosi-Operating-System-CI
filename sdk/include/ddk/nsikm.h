/*
 * PROJECT:     LiberNT kernel-mode network store (NSI)
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Provider and consumer API of the network store hosted in netio.sys
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * A provider owns the rows of one (module, table) pair and answers requests
 * from its own data under its own locks; the store keeps only the registry,
 * the per-table change sequence and the pending change requests.
 * Row layouts are the ones of the user-mode NSI tables (sdk/include/wine/nsi.h).
 * Enumerate and GetAll are called at the consumer's IRQL, which is
 * PASSIVE_LEVEL for the \Device\Nsi proxy. NsiNotifyChange may be called
 * at or below DISPATCH_LEVEL.
 *
 * A change request is an IRP: NsiRequestChangeNotificationKm marks it
 * pending and queues it, returning STATUS_PENDING; the next NsiNotifyChange
 * on that table completes it with STATUS_SUCCESS and Information set to the
 * table's change sequence, cancellation completes it with STATUS_CANCELLED.
 * A change completes the requests queued when it is raised; one queued from a
 * completion routine waits for the next change.
 * The IRP's current stack location must be valid: a dispatch routine passes
 * its IRP as is, a kernel caller that builds the IRP sets its completion
 * routine and then calls IoSetNextIrpStackLocation before requesting.
 *
 * Deregistration: NsiDeregisterProvider unlinks the provider, waits for every
 * call that holds it (consumer requests and NsiNotifyChange alike, the store
 * references the handle under its lock before touching it) and then cancels
 * the requests still queued. A change signalled for a handle that is being or
 * has been deregistered is dropped. A producer must nevertheless stop raising
 * changes before it deregisters: once the call has returned the handle value
 * may belong to a later registration.
 */

#ifndef _NSIKM_
#define _NSIKM_

#pragma once

#include <netiodef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NSI_PARAM_RW      0
#define NSI_PARAM_DYNAMIC 1
#define NSI_PARAM_STATIC  2

typedef enum _NSI_CHANGE_TYPE
{
    NsiChangeAdd = 1,
    NsiChangeDelete,
    NsiChangeParameter,
    NsiChangeBulk
} NSI_CHANGE_TYPE;

typedef struct _NSI_ROW_SIZES
{
    ULONG Key;
    ULONG Rw;
    ULONG Dynamic;
    ULONG Static;
} NSI_ROW_SIZES, *PNSI_ROW_SIZES;

typedef struct _NSI_ENUMERATE_REQUEST
{
    ULONG FirstArg;
    ULONG SecondArg;
    PVOID KeyData;
    PVOID RwData;
    PVOID DynamicData;
    PVOID StaticData;
    ULONG Count;
} NSI_ENUMERATE_REQUEST, *PNSI_ENUMERATE_REQUEST;

typedef
NTSTATUS
(NTAPI *PNSI_PROVIDER_ENUMERATE)(
    _In_opt_ PVOID Context,
    _Inout_ PNSI_ENUMERATE_REQUEST Request);

typedef
NTSTATUS
(NTAPI *PNSI_PROVIDER_GET_ALL)(
    _In_opt_ PVOID Context,
    _In_ ULONG FirstArg,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _Out_writes_bytes_opt_(RwSize) PVOID Rw,
    _Out_writes_bytes_opt_(DynamicSize) PVOID Dynamic,
    _Out_writes_bytes_opt_(StaticSize) PVOID Static);

typedef
NTSTATUS
(NTAPI *PNSI_PROVIDER_GET_PARAMETER)(
    _In_opt_ PVOID Context,
    _In_ ULONG FirstArg,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _In_ ULONG ParamType,
    _In_ ULONG DataOffset,
    _Out_writes_bytes_(DataSize) PVOID Data,
    _In_ ULONG DataSize);

/* Actions of NsiSetAllParameters, with the values Windows passes: the Set*
 * calls write an existing row (0), the Create* calls add a row and fail on an
 * existing one (1), SetTcpEntry with MIB_TCP_STATE_DELETE_TCB resets a
 * connection (2), the Delete* calls remove a row (3) and FlushIpNetTable2
 * empties an interface's neighbour table (4). Actions 2 and 3 pass no
 * read-write section; action 4 passes the interface LUID as its key and no
 * section. */
/* The largest read-write, dynamic or static section a provider may register.
 *
 * A section crosses from user mode through nsiproxy in one bounded buffer, so a provider that
 * registered a larger one could be read and never written to. Registration refuses it instead,
 * where the cause is visible. The largest today is the NDIS interface-information row at 1092
 * bytes. */
#define NSI_MAX_SECTION_SIZE 4096

typedef enum _NSI_SET_ACTION
{
    NsiSetDefault = 0,
    NsiSetCreateOnly = 1,
    NsiSetDeleteTcb = 2,
    NsiSetDelete = 3,
    NsiSetFlush = 4
} NSI_SET_ACTION;

/* Applies Action to the row named by Key. Called at PASSIVE_LEVEL with KeySize
 * equal to the provider's key size (a NET_LUID for NsiSetFlush) and RwSize equal
 * to its read-write size, or 0 for NsiSetDeleteTcb, NsiSetDelete and NsiSetFlush. For NsiSetDefault, fields equal to what a read returns
 * now are left unchanged, so a caller can read a row, change some fields and
 * write it back. */
typedef
NTSTATUS
(NTAPI *PNSI_PROVIDER_SET_ALL)(
    _In_opt_ PVOID Context,
    _In_ ULONG Action,
    _In_reads_bytes_(KeySize) const VOID *Key,
    _In_ ULONG KeySize,
    _In_reads_bytes_(RwSize) const VOID *Rw,
    _In_ ULONG RwSize);

typedef struct _NSI_PROVIDER_DISPATCH
{
    ULONG Size;                          /* bytes the provider filled in */
    NSI_ROW_SIZES RowSizes;
    PNSI_PROVIDER_ENUMERATE Enumerate;
    PNSI_PROVIDER_GET_ALL GetAll;
    PNSI_PROVIDER_GET_PARAMETER GetParameter;
    PNSI_PROVIDER_SET_ALL SetAll;        /* optional; only read when Size covers it */
    ULONG Flags;                         /* NSI_PROVIDER_FLAG_*; only read when Size covers it */
} NSI_PROVIDER_DISPATCH, *PNSI_PROVIDER_DISPATCH;

/* The table has no change notification: NsiRequestChangeNotification fails with
 * STATUS_INVALID_PARAMETER, as Windows does for its TCP connection and UDP endpoint tables */
#define NSI_PROVIDER_FLAG_NO_CHANGE_NOTIFICATION 0x00000001

/* The smallest dispatch NsiRegisterProvider accepts (before SetAll existed) */
#define NSI_PROVIDER_DISPATCH_SIZE_V1 \
    (FIELD_OFFSET(NSI_PROVIDER_DISPATCH, GetParameter) + sizeof(PNSI_PROVIDER_GET_PARAMETER))

typedef struct _NSI_PROVIDER *PNSI_PROVIDER;

NTSTATUS
NTAPI
NsiRegisterProvider(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ const NSI_PROVIDER_DISPATCH *Dispatch,
    _In_opt_ PVOID Context,
    _Out_ PNSI_PROVIDER *Provider);

VOID
NTAPI
NsiDeregisterProvider(
    _In_ PNSI_PROVIDER Provider);

VOID
NTAPI
NsiNotifyChange(
    _In_ PNSI_PROVIDER Provider,
    _In_ NSI_CHANGE_TYPE Type,
    _In_reads_bytes_opt_(KeySize) const VOID *Key,
    _In_ ULONG KeySize);

NTSTATUS
NTAPI
NsiRequestChangeNotificationKm(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ PIRP Irp);

VOID
NTAPI
NsiCancelChangeNotificationsKm(
    _In_ PFILE_OBJECT FileObject);

VOID
NTAPI
NsiCancelChangeNotificationsByDeviceKm(
    _In_ PDEVICE_OBJECT DeviceObject);

NTSTATUS
NTAPI
NsiQueryTableSizesKm(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _Out_ PNSI_ROW_SIZES Sizes);

NTSTATUS
NTAPI
NsiEnumerateAllParametersKm(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ const NSI_ROW_SIZES *Sizes,
    _Inout_ PNSI_ENUMERATE_REQUEST Request);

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
    _Out_writes_bytes_opt_(Sizes->Static) PVOID Static);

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
    _In_ ULONG DataSize);

/* The network store calls that other drivers import from netio.sys by name.
 * Store is the first argument of the user-mode calls of the same name and
 * reaches the provider as FirstArg. Their prototypes are opt-in with
 * NSIKM_STORE_CALLS, because the user-mode prototypes of the same names in
 * wine/nsi.h are included next to this header by some drivers. */

/* Which row a change notification is about. KeyLength 0 means no row: the
 * notification sent at registration when the caller asked for one. */
typedef struct _NSI_CHANGE_KEY
{
    PVOID Key;
    ULONG KeyLength;
} NSI_CHANGE_KEY, *PNSI_CHANGE_KEY;

/* What changed in the row. Drivers read only ParameterOffset, the offset in
 * the read-write row of the changed field. The store does not know which
 * field changed and passes NSI_CHANGE_WHOLE_ROW. */
typedef struct _NSI_CHANGE_PARAMETER
{
    UCHAR Reserved[0x14];
    ULONG ParameterOffset;
    UCHAR Reserved2[8];
} NSI_CHANGE_PARAMETER, *PNSI_CHANGE_PARAMETER;

#define NSI_CHANGE_WHOLE_ROW MAXULONG

/* NotificationType takes the MIB_NOTIFICATION_TYPE values */
typedef
VOID
(NTAPI *PNSI_CHANGE_CALLBACK)(
    _In_opt_ PVOID Context,
    _In_ const NSI_CHANGE_KEY *Key,
    _In_ const NSI_CHANGE_PARAMETER *Parameter,
    _In_ ULONG NotificationType);

#ifdef NSIKM_STORE_CALLS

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
    _In_ ULONG DataOffset);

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
    _In_ ULONG StaticSize);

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
    _In_ ULONG RwSize);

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
    _In_ ULONG Flags);

VOID
NTAPI
NsiFreeTable(
    _In_opt_ PVOID Keys,
    _In_opt_ PVOID Rw,
    _In_opt_ PVOID Dynamic,
    _In_opt_ PVOID Static);

NTSTATUS
NTAPI
NsiRegisterChangeNotification(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ PNSI_CHANGE_CALLBACK Callback,
    _In_ BOOLEAN InitialNotification,
    _In_opt_ PVOID Context,
    _Out_ PHANDLE Handle);

NTSTATUS
NTAPI
NsiDeregisterChangeNotification(
    _In_ const NPI_MODULEID *Module,
    _In_ ULONG Table,
    _In_ HANDLE Handle);

#endif /* NSIKM_STORE_CALLS */

#ifdef __cplusplus
}
#endif

#endif
