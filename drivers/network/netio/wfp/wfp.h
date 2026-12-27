/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform filter engine, internal declarations
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#ifndef _NETIO_WFP_H_
#define _NETIO_WFP_H_

#include <ntifs.h>
#include <ndis.h>
#include <fwpsk.h>
#include <fwpmk.h>
#include <ntstrsafe.h>
#include <drivers/wfp/wfpshim.h>
#include <drivers/wfp/wfpioctl.h>

#define WFP_TAG 'pfWN'

#define WFP_STATE_UNCOMMITTED    0x01
#define WFP_STATE_DELETE_PENDING 0x02

#define WFP_MAX_LAYERS 128

typedef struct _WFP_LAYER
{
    GUID Key;
    const GUID *Fields;
    ULONG FieldCount;
} WFP_LAYER;

typedef struct _WFP_SESSION
{
    LIST_ENTRY Link;
    UINT32 Flags;
    UINT32 TransactionTimeout;
    BOOLEAN InTransaction;
} WFP_SESSION, *PWFP_SESSION;

typedef struct _WFP_PROVIDER
{
    LIST_ENTRY Link;
    GUID Key;
    PWFP_SESSION Owner;
    UCHAR State;
} WFP_PROVIDER, *PWFP_PROVIDER;

typedef struct _WFP_SUBLAYER
{
    LIST_ENTRY Link;
    GUID Key;
    UINT16 Weight;
    PWFP_SESSION Owner;
    UCHAR State;
} WFP_SUBLAYER, *PWFP_SUBLAYER;

typedef struct _WFP_CALLOUT
{
    LIST_ENTRY Link;
    GUID Key;
    UINT32 Id;
    LONG References;
    BOOLEAN Added;
    BOOLEAN Registered;
    UCHAR State;
    PWFP_SESSION Owner;
    UINT16 LayerId;
    UINT32 Flags;
    UCHAR Version;
    PVOID ClassifyFn;
    FWPS_CALLOUT_NOTIFY_FN0 NotifyFn;
    FWPS_CALLOUT_FLOW_DELETE_NOTIFY_FN0 FlowDeleteFn;
    LONG FlowContexts;
    LONG Active;
} WFP_CALLOUT, *PWFP_CALLOUT;

typedef struct _WFP_FILTER
{
    LIST_ENTRY Link;
    LONG References;
    GUID Key;
    UINT16 LayerId;
    UCHAR State;
    BOOLEAN Notified;
    PWFP_SESSION Owner;
    PWFP_SUBLAYER SubLayer;
    PWFP_CALLOUT Callout;
    UINT64 Weight;
    UINT32 Flags;
    NTSTATUS NotifyStatus;
    DECLSPEC_ALIGN(8) LONG64 Hits;                 /* classify hits; M3 stage 0 telemetry */
    struct _WFP_FILTER *Next;
    FWPS_FILTER0 Runtime;
} WFP_FILTER, *PWFP_FILTER;

typedef struct _WFP_FLOW_CONTEXT
{
    LIST_ENTRY Link;
    struct _WFP_FLOW_CONTEXT *Next;
    UINT16 LayerId;
    PWFP_CALLOUT Callout;
    UINT64 Context;
    LONG Active;
    BOOLEAN Removed;
} WFP_FLOW_CONTEXT, *PWFP_FLOW_CONTEXT;

typedef struct _WFP_FLOW
{
    LIST_ENTRY Link;
    UINT64 Id;
    ULONG64 EndpointId;
    ULONG LocalAddress;
    ULONG RemoteAddress;
    USHORT LocalPort;
    USHORT RemotePort;
    UCHAR Protocol;
    BOOLEAN Outbound;
    BOOLEAN Loopback;
    LIST_ENTRY Contexts;
} WFP_FLOW, *PWFP_FLOW;

typedef struct _WFP_INJECTION
{
    LIST_ENTRY Link;
    ADDRESS_FAMILY Family;
    UINT32 Flags;
    LONG Pending;
    BOOLEAN Closing;
} WFP_INJECTION, *PWFP_INJECTION;

typedef struct _WFP_PACKET
{
    LIST_ENTRY Link;
    PNET_BUFFER_LIST NetBufferList;
    LONG References;
    PMDL Mdl;
    PVOID Buffer;
    WFP_SHIM_TAG Tag;
    FWPS_INJECT_COMPLETE0 CompletionFn;
    HANDLE CompletionContext;
    PWFP_INJECTION Injection;
    LONG Pending;
    NTSTATUS Status;
    BOOLEAN Owned;
} WFP_PACKET, *PWFP_PACKET;

typedef
PVOID
(WFP_LAYER_DATA_ROUTINE)(
    _In_opt_ PVOID Context);
typedef WFP_LAYER_DATA_ROUTINE *PWFP_LAYER_DATA_ROUTINE;

extern const WFP_LAYER WfpLayers[];
extern const ULONG WfpLayerCount;

extern KSPIN_LOCK WfpLock;
extern LIST_ENTRY WfpCallouts;
extern LONG WfpLayerFilters[WFP_MAX_LAYERS];
extern NDIS_HANDLE WfpNblPool;

VOID
WfpInitialize(VOID);

PWFP_CALLOUT
WfpFindCalloutById(
    _In_ UINT32 Id);

VOID
WfpDereferenceCallout(
    _In_ PWFP_CALLOUT Callout);

PWFP_FLOW_CONTEXT
WfpFindFlowContextLocked(
    _In_ UINT64 FlowId,
    _In_ UINT16 LayerId,
    _In_ PWFP_CALLOUT Callout);

VOID
WfpDeleteFlowContext(
    _In_ PWFP_FLOW_CONTEXT FlowContext);

/* Pended classifications (pend.c, state in the wfp-pend crate) */
#define WFP_CLASSIFY_CONTEXT_MAGIC 0x43706657

/* Mirrors wfp_pend::PendKey */
typedef struct _WFP_PEND_KEY
{
    UINT64 EndpointId;
    UINT64 FlowKey;
    UINT64 FilterId;
    UINT32 CalloutId;
    UINT16 LayerId;
    UINT16 Reserved;
} WFP_PEND_KEY, *PWFP_PEND_KEY;
/* Same layout asserted on the Rust side (pend-rs) */
C_ASSERT(sizeof(WFP_PEND_KEY) == 32);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, FlowKey) == 8);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, FilterId) == 16);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, CalloutId) == 24);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, LayerId) == 28);

/* Reauthorizations of one operation that may pend again before it fails closed */
#define WFP_PEND_MAX_REPENDS 3

/* The classifyContext / completionHandle a callout receives during an ALE authorization */
typedef struct _WFP_CLASSIFY_CONTEXT
{
    ULONG Magic;
    BOOLEAN CanPend;
    UCHAR PendKind;
    UINT16 LayerId;
    UINT64 EndpointId;
    UINT64 FlowKey;
    UINT64 FilterId;
    UINT32 CalloutId;
    UINT64 Handle;
} WFP_CLASSIFY_CONTEXT, *PWFP_CLASSIFY_CONTEXT;

typedef enum _WFP_PEND_OUTCOME
{
    WfpPendPermit,
    WfpPendBlock,
    WfpPendReauthorize,
    WfpPendCancelled,
    WfpPendStillPending
} WFP_PEND_OUTCOME;

NTSTATUS
WfpPendInitialize(VOID);

BOOLEAN
WfpPendIsPended(
    _In_ const WFP_CLASSIFY_CONTEXT *Context);

WFP_PEND_OUTCOME
WfpPendWait(
    _In_ UINT64 Handle,
    _In_ BOOLEAN CanWait,
    _Out_ PUINT32 Action);

BOOLEAN
WfpPendAttach(
    _In_ UINT64 Handle,
    _In_ PWFP_SHIM_PEND_WAITER Waiter);

UINT64
WfpPendFindInbound(
    _In_ UINT64 EndpointId,
    _In_ UINT64 FlowKey,
    _In_ UINT16 LayerId);

VOID
WfpPendCancelEndpoint(
    _In_ UINT64 EndpointId);

VOID
WfpPendCancelCallout(
    _In_ UINT32 CalloutId);

ULONG
WfpPendUsed(VOID);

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
    _Out_ FWPS_CLASSIFY_OUT0 *ClassifyOut);

VOID
WfpClassify(
    _In_ UINT16 LayerId,
    _In_reads_(ValueCount) FWPS_INCOMING_VALUE0 *Values,
    _In_ ULONG ValueCount,
    _In_ const FWPS_INCOMING_METADATA_VALUES0 *Metadata,
    _In_ UINT64 FlowId,
    _In_opt_ PWFP_LAYER_DATA_ROUTINE LayerDataRoutine,
    _In_opt_ PVOID LayerDataContext,
    _Out_ FWPS_CLASSIFY_OUT0 *ClassifyOut);

PWFP_PACKET
WfpCreatePacket(
    _In_reads_bytes_opt_(HeaderLength) const VOID *Header,
    _In_ ULONG HeaderLength,
    _In_reads_bytes_opt_(DataLength) const VOID *Data,
    _In_ ULONG DataLength,
    _In_ ULONG DataOffset,
    _In_ const WFP_SHIM_TAG *Tag);

VOID
WfpDereferencePacket(
    _In_ PWFP_PACKET Packet);

NTSTATUS
WfpCreateDevice(
    _In_ PDRIVER_OBJECT DriverObject);


/* ---------------- M3 stage 0: enforcement mode (mode.c) ---------------- */
extern volatile LONG g_WfpEnforcementMode;

VOID
WfpInitializeMode(VOID);

BOOLEAN
WfpModeEnforcing(VOID);

ULONG
WfpCurrentMode(VOID);

NTSTATUS
WfpSetEnforcementMode(
    _In_reads_bytes_(InputLength) PVOID Buffer,
    _In_ ULONG InputLength);

/* ---------------- M3 stage 0: event ring (events.c) ---------------- */
VOID
WfpInitializeEvents(VOID);

VOID
WfpEmitModeEvent(
    _In_ ULONG OldMode,
    _In_ ULONG NewMode,
    _In_ HANDLE ProcessId,
    _In_ NTSTATUS Result);

VOID
WfpEmitClassifyEvent(
    _In_ ULONG Type,
    _In_ UINT16 LayerId,
    _In_ UINT64 FilterId,
    _In_ ULONG LocalAddress,
    _In_ ULONG RemoteAddress,
    _In_ USHORT LocalPort,
    _In_ USHORT RemotePort,
    _In_ UCHAR Protocol,
    _In_ UCHAR Direction);

NTSTATUS
WfpEnumEvents(
    _Out_writes_bytes_(OutputLength) PVOID Buffer,
    _In_ ULONG OutputLength,
    _Out_ PULONG_PTR Information);

NTSTATUS
WfpQueryFilterStats(
    _In_ UINT64 FilterId,
    _Out_ PWFP_IOCTL_FILTER_STATS Stats);

#endif
