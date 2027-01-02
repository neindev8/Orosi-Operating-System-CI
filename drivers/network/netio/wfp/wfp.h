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

NTSTATUS
WfpSaControl(HANDLE Session, PLIST_ENTRY Contexts, ULONG Code, PVOID Buffer,
             ULONG InputLength, ULONG OutputLength, PULONG_PTR Information);

VOID
WfpSaCleanup(PLIST_ENTRY Contexts);

NTSTATUS
WfpSaEnumerate(HANDLE Session, PLIST_ENTRY Contexts, PLIST_ENTRY Cursors, ULONG Code,
               const WFP_IOCTL_CURSOR *Request, const WFP_IOCTL_SA_OPEN *Selector,
               PVOID Buffer, ULONG Length, PULONG_PTR Information);

VOID
WfpSaCloseCursors(PLIST_ENTRY Cursors);

#define WFP_STATE_UNCOMMITTED    0x01
#define WFP_STATE_DELETE_PENDING 0x02

#define WFP_MAX_LAYERS 128

typedef struct _WFP_LAYER
{
    GUID Key;
    const GUID *Fields;
    ULONG FieldCount;
} WFP_LAYER;

/* What an object was added with that only management reads (FwpmXxxGet*, FwpmXxxEnum0): its
   display data, flags and provider. Kept in nonpaged memory with the strings and data after it. */
typedef struct _WFP_MGMT
{
    LIST_ENTRY Link;            /* callouts: queued for freeing when their Fwpm object goes */
    PWSTR Name;                 /* NULL: added without one */
    PWSTR Description;
    ULONG NameBytes;            /* with the NUL, 0 without a name */
    ULONG DescriptionBytes;
    UINT32 Flags;
    BOOLEAN HasProvider;
    GUID ProviderKey;
    FWP_BYTE_BLOB ProviderData;
} WFP_MGMT, *PWFP_MGMT;

typedef struct _WFP_SESSION
{
    LIST_ENTRY Link;
    UINT32 Flags;
    UINT32 TransactionTimeout;
    BOOLEAN InTransaction;
    UINT64 Id;   /* never reused, so a closed session cannot be mistaken for a later one */
} WFP_SESSION, *PWFP_SESSION;

typedef struct _WFP_PROVIDER
{
    LIST_ENTRY Link;
    GUID Key;
    UINT64 OwnerSession;   /* id of the dynamic session that owns it, 0 for none */
    UCHAR State;
    PWFP_MGMT Mgmt;         /* in the same allocation: the name, the flags, the provider data */
    ULONG ServiceNameBytes; /* with the NUL, 0 without a service name */
    PWSTR ServiceName;      /* in the same allocation */
} WFP_PROVIDER, *PWFP_PROVIDER;

typedef struct _WFP_PROVIDER_CONTEXT
{
    LIST_ENTRY Link;
    GUID Key;
    UINT64 Id;             /* never reused, so a stale id names nothing rather than something new */
    UINT64 OwnerSession;   /* id of the dynamic session that owns it, 0 for none */
    UCHAR State;
    UINT32 Type;           /* FWPM_PROVIDER_CONTEXT_TYPE */
    PWFP_MGMT Mgmt;        /* in the same allocation: the name, the flags, the provider */
    ULONG DataBytes;       /* the general context blob, 0 without one */
    PUCHAR Data;           /* in the same allocation */
} WFP_PROVIDER_CONTEXT, *PWFP_PROVIDER_CONTEXT;

typedef struct _WFP_SUBLAYER
{
    LIST_ENTRY Link;
    GUID Key;
    UINT16 Weight;
    UINT64 OwnerSession;   /* id of the dynamic session that owns it, 0 for none */
    UCHAR State;
    PWFP_MGMT Mgmt;        /* in the same allocation; NULL for the built-in universal sublayer */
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
    UINT64 OwnerSession;   /* id of the dynamic session that owns it, 0 for none */
    UINT16 LayerId;
    UINT32 Flags;
    UCHAR Version;
    PVOID ClassifyFn;
    FWPS_CALLOUT_NOTIFY_FN0 NotifyFn;
    FWPS_CALLOUT_FLOW_DELETE_NOTIFY_FN0 FlowDeleteFn;
    LONG FlowContexts;
    LONG Active;
    PWFP_MGMT Mgmt;        /* own allocation while Added, else NULL */
} WFP_CALLOUT, *PWFP_CALLOUT;

typedef struct _WFP_FILTER
{
    LIST_ENTRY Link;
    LONG References;
    GUID Key;
    UINT16 LayerId;
    UCHAR State;
    BOOLEAN Notified;
    UINT64 OwnerSession;   /* id of the dynamic session that owns it, 0 for none */
    PWFP_SUBLAYER SubLayer;
    PWFP_CALLOUT Callout;
    UINT64 Weight;
    UINT32 Flags;
    NTSTATUS NotifyStatus;
    DECLSPEC_ALIGN(8) LONG64 Hits;                 /* classify hits; M3 stage 0 telemetry */
    PWFP_MGMT Mgmt;        /* in the same allocation */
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

/* What a callout asked for at an authorisation, kept until the state that authorisation creates
   exists to carry it. One per endpoint, and taken by the first state made for that endpoint. */
typedef struct _WFP_PENDING_OPTIONS
{
    LIST_ENTRY Link;
    ULONG64 EndpointId;
    ULONG64 Recorded;
    BOOLEAN MulticastStateSet;
    BOOLEAN LooseSourceMapping;
    ULONG MulticastState;
    ULONG UnicastLifetime;
    ULONG McastBcastLifetime;
} WFP_PENDING_OPTIONS, *PWFP_PENDING_OPTIONS;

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
    BOOLEAN Aborted;
    /* what a callout has told the engine about this flow with FwpsClassifyOptionSet0. Recorded
       under WfpLock; see the note there on which of them the stack acts upon. */
    BOOLEAN MulticastStateSet;
    BOOLEAN LooseSourceMapping;
    ULONG MulticastState;
    ULONG UnicastLifetime;
    ULONG McastBcastLifetime;
    /* when this state was last used, in interrupt time, so that a silence can end it */
    ULONG64 LastActivity;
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

BOOLEAN
WfpSessionInTransaction(
    _In_ HANDLE Handle);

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

/* A filter or enumeration template condition as wfp-pend's filter_enum.rs compares them: an interval
   of a 128-bit ordered key, an exact value or an opaque one (see filter_enum.rs) */
#define WFP_ENUM_COND_INTERVAL 0
#define WFP_ENUM_COND_EXACT    1
#define WFP_ENUM_COND_OPAQUE   2
#define WFP_ENUM_COND_CASE_INSENSITIVE 0x1
typedef struct _WFP_ENUM_COND
{
    UINT16 Field;
    UCHAR Kind;
    UCHAR Flags;
    UINT32 MatchType;
    UINT64 Low[2];          /* low 64 bits first */
    UINT64 High[2];
    const UCHAR *Data;
    UINT32 Length;
    UINT32 Reserved;
} WFP_ENUM_COND, *PWFP_ENUM_COND;
/* Same layout asserted on the Rust side (filter_enum.rs) */
C_ASSERT(FIELD_OFFSET(WFP_ENUM_COND, Low) == 8);
C_ASSERT(FIELD_OFFSET(WFP_ENUM_COND, High) == 24);
C_ASSERT(FIELD_OFFSET(WFP_ENUM_COND, Data) == 40);

/* Pended classifications (pend.c, state in the wfp-pend crate) */
#define WFP_CLASSIFY_CONTEXT_MAGIC 0x43706657

/* Mirrors wfp_pend::PendKey: who pended (filter, callout) and the flow it pended for, compared
   in full when an inbound retransmission looks for its verdict */
typedef struct _WFP_PEND_KEY
{
    UINT64 EndpointId;
    UINT64 FilterId;
    UCHAR LocalAddress[16];     /* IPv4: first four bytes, as carried in the flow */
    UCHAR RemoteAddress[16];
    UINT32 CalloutId;
    UINT16 LayerId;
    UINT16 LocalPort;
    UINT16 RemotePort;
    UCHAR Protocol;
    UCHAR Flags;                /* WFP_PEND_KEY_CAN_PEND */
    UINT32 Reserved;
} WFP_PEND_KEY, *PWFP_PEND_KEY;
/* Same layout asserted on the Rust side (pend-rs) */
C_ASSERT(sizeof(WFP_PEND_KEY) == 64);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, FilterId) == 8);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, LocalAddress) == 16);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, RemoteAddress) == 32);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, CalloutId) == 48);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, LayerId) == 52);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, LocalPort) == 54);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, RemotePort) == 56);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, Protocol) == 58);
C_ASSERT(FIELD_OFFSET(WFP_PEND_KEY, Flags) == 59);
#define WFP_PEND_KEY_CAN_PEND 0x1

/* A completed pended classification: the callout's verdict for its own filter */
typedef struct _WFP_PEND_VERDICT
{
    UINT64 FilterId;
    UINT32 CalloutId;
    UINT32 Action;      /* FWP_ACTION_* as completed, or WFP_PEND_ACTION_REAUTHORIZE */
    UINT32 Rights;
} WFP_PEND_VERDICT, *PWFP_PEND_VERDICT;
#define WFP_PEND_ACTION_REAUTHORIZE 0xFFFFFFFF

/* Reauthorizations of one operation that may pend again before it fails closed */
#define WFP_PEND_MAX_REPENDS 3

/* What the engine carries from a pended classification to the one that resumes it: every
   verdict completed so far for this operation, each standing in once for its own filter's
   callout, and whether the classification that pended was a reauthorization (the next one is
   classified with the same flags). Kept in the pend table entry while the engine holds it. */
#define WFP_PEND_MAX_VERDICTS (WFP_PEND_MAX_REPENDS + 1)
#define WFP_PEND_RESUME_WORDS 16
typedef struct _WFP_PEND_RESUME
{
    UINT32 Count;
    UINT32 Repends;
    BOOLEAN Reauthorize;
    /* The pended classify was at ALE_CONNECT_REDIRECT: its outcome only releases the connect to
       ALE_AUTH_CONNECT */
    BOOLEAN Redirect;
    /* The filter of a BLOCK that was in place when a callout pended, 0 = none. Kept through
       reauthorizations: it still blocks unless a filter permits explicitly. */
    UINT64 StandingBlock;
    WFP_PEND_VERDICT Verdicts[WFP_PEND_MAX_VERDICTS];
} WFP_PEND_RESUME, *PWFP_PEND_RESUME;
C_ASSERT(sizeof(WFP_PEND_RESUME) <= WFP_PEND_RESUME_WORDS * sizeof(UINT64));

/* WFP_CLASSIFY_CONTEXT.PendKind */
#define WFP_PEND_KIND_CLASSIFY  1
#define WFP_PEND_KIND_OPERATION 2

/* The completionHandle a callout receives during an ALE authorization (callouts get no
   classifyContext there) */

typedef struct _WFP_CLASSIFY_CONTEXT
{
    ULONG Magic;
    BOOLEAN CanPend;
    UCHAR PendKind;
    WFP_PEND_KEY Key;           /* FilterId and CalloutId: the callout being called */
    UINT64 Handle;              /* the pended context of this classification, 0 = none */
    /* Classifying again after completions: their verdicts stand in for their filters' callouts */
    const WFP_PEND_RESUME *Resume;
    UINT64 StandingBlock;       /* out: the BLOCK in place when the callout pended, 0 = none */
    struct _WFP_CONNECT_REDIRECT *Redirect;  /* ALE_CONNECT_REDIRECT_V4 only, while it is classified */
    struct _WFP_REDIRECT_RECORDS *RedirectRecords;  /* ALE_AUTH_CONNECT_V4: the connection's, NULL = none */
} WFP_CLASSIFY_CONTEXT, *PWFP_CLASSIFY_CONTEXT;

/* The redirect records of a connection that a callout redirected with a target process, as
   FwpsQueryConnectionRedirectState0 reads them at ALE_AUTH_CONNECT_V4. Kept until the endpoint
   closes; a classify holds a reference while it runs. */
typedef struct _WFP_REDIRECT_RECORDS
{
    LIST_ENTRY Link;
    ULONG Magic;
    LONG RefCount;
    UINT64 EndpointId;
    HANDLE RedirectHandle;              /* localRedirectHandle of the applied request */
    PVOID RedirectContext;              /* localRedirectContext of the applied request, owned here */
} WFP_REDIRECT_RECORDS, *PWFP_REDIRECT_RECORDS;

#define WFP_REDIRECT_RECORDS_MAGIC 0x72526657 /* 'WfRr' */

/* The connect request of one ALE_CONNECT_REDIRECT_V4 classification, which a callout may acquire
   and apply while its classifyFn runs */
typedef struct _WFP_CONNECT_REDIRECT
{
    LIST_ENTRY Link;                    /* on the list of running connect redirect classifies */
    PWFP_CLASSIFY_CONTEXT Context;
    FWPS_CONNECT_REQUEST0 Original;
    FWPS_CONNECT_REQUEST0 *Writable;    /* acquired by a callout; freed when the classify ends */
    BOOLEAN Applied;
    ULONG TargetPid;                    /* localRedirectTargetPID of the applied request */
    SOCKADDR_STORAGE Remote;            /* remoteAddressAndPort of the applied request */
    UINT64 Handle;                      /* kept after a pend (Context NULL): its classify handle */
    UINT64 EndpointId;                  /* kept after a pend: the endpoint of the connect */
} WFP_CONNECT_REDIRECT, *PWFP_CONNECT_REDIRECT;

VOID
WfpRedirectRecordsCreate(
    _Inout_ struct _WFP_CONNECT_REDIRECT *Redirect,
    _In_ UINT64 EndpointId);

PWFP_REDIRECT_RECORDS
WfpRedirectRecordsFind(
    _In_ UINT64 EndpointId);

VOID
WfpRedirectRecordsRelease(
    _In_opt_ PWFP_REDIRECT_RECORDS Records);

VOID
WfpRedirectRecordsClose(
    _In_ UINT64 EndpointId);

VOID
WfpRedirectKeep(
    _Inout_ PWFP_CONNECT_REDIRECT Redirect,
    _In_ UINT64 Handle,
    _In_ UINT64 EndpointId);

PWFP_CONNECT_REDIRECT
WfpRedirectTake(
    _In_ UINT64 Handle);

VOID
WfpRedirectFree(
    _In_ PWFP_CONNECT_REDIRECT Redirect);

VOID
WfpRedirectDropEndpoint(
    _In_ UINT64 EndpointId);

VOID
WfpRedirectBegin(
    _Inout_ PWFP_CONNECT_REDIRECT Redirect,
    _Inout_ PWFP_CLASSIFY_CONTEXT Context);

VOID
WfpRedirectEnd(
    _Inout_ PWFP_CONNECT_REDIRECT Redirect);

typedef enum _WFP_PEND_OUTCOME
{
    WfpPendCompleted,
    WfpPendReauthorize,
    WfpPendCancelled,
    WfpPendStillPending
} WFP_PEND_OUTCOME;

#define WFP_IDENTITY_SIGNATURE 'dIfW'

typedef struct _WFP_SHIM_IDENTITY
{
    ULONG Signature;            /* WFP_IDENTITY_SIGNATURE */
    volatile LONG References;
    HANDLE ProcessId;
    ULONG SessionId;
    PACCESS_TOKEN Token;        /* referenced primary token */
    FWP_BYTE_BLOB AppId;        /* lowercased NT image path with its NUL; empty when unknown */
    PSID UserSid;               /* NULL when unknown; points into AccessStorage */
    PVOID AccessStorage;        /* nonpaged copy of the token groups and privileges */
    SID_AND_ATTRIBUTES_HASH SidHash;
    SID_AND_ATTRIBUTES_HASH RestrictedSidHash;
    TOKEN_ACCESS_INFORMATION Access;
    FWP_BYTE_BLOB AccessBlob;   /* ALE_USER_ID value; empty when the token could not be read */
    ULONG PackageSid[SECURITY_MAX_SID_SIZE / sizeof(ULONG)];  /* Access.PackageSid of an AppContainer */
} WFP_SHIM_IDENTITY;

NTSTATUS
WfpCheckUserAccess(
    _In_ const FWP_BYTE_BLOB *TokenAccess,
    _In_ const FWP_BYTE_BLOB *SecurityDescriptor,
    _Out_ PBOOLEAN Granted);

NTSTATUS
WfpPendInitialize(VOID);

BOOLEAN
WfpPendIsPended(
    _In_ const WFP_CLASSIFY_CONTEXT *Context);

WFP_PEND_OUTCOME
WfpPendWait(
    _In_ UINT64 Handle,
    _In_ BOOLEAN CanWait,
    _Out_ PWFP_PEND_VERDICT Verdict,
    _Out_ PWFP_PEND_RESUME Resume);

VOID
WfpPendStoreResume(
    _In_ UINT64 Handle,
    _In_ const WFP_PEND_RESUME *Resume);

BOOLEAN
WfpPendSealUnlessPended(
    _In_ UINT64 Handle);

VOID
WfpPendDrop(
    _In_ UINT64 Handle);

BOOLEAN
WfpPendAttach(
    _In_ UINT64 Handle,
    _In_ PWFP_SHIM_PEND_WAITER Waiter);

UINT64
WfpPendFindInbound(
    _In_ const WFP_PEND_KEY *Key);

VOID
WfpPendCancelEndpoint(
    _In_ UINT64 EndpointId);

VOID
WfpPendCancelCallout(
    _In_ UINT32 CalloutId);

ULONG
WfpPendUsed(VOID);

#ifdef WFP_TEST_HOOKS
VOID
WfpTestArmCancelAfterCallout(
    _In_ BOOLEAN Armed);
#endif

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

BOOLEAN
WfpFindStreamEndpoint(
    _In_ UINT64 FlowId,
    _Out_ PULONG64 EndpointId);

BOOLEAN
WfpAbortStreamFlow(
    _In_ UINT64 FlowId,
    _Out_ PULONG64 EndpointId);

VOID
WfpRecordClassifyOption(
    _In_ ULONG64 EndpointId,
    _In_ ULONG Option,
    _In_ ULONG Value);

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

BOOLEAN
WfpTokenIsSystem(PACCESS_TOKEN Token);

VOID
WfpBfeInitialize(VOID);

NTSTATUS
WfpBfeRegister(PVOID File, PACCESS_TOKEN Token, BOOLEAN Ready);

BOOLEAN
WfpBfeOwner(PVOID File);

VOID
WfpBfeDisconnect(PVOID File);

VOID
WfpInitializeMode(VOID);

BOOLEAN
WfpModeEnforcing(VOID);

ULONG
WfpCurrentMode(VOID);

NTSTATUS
WfpSetEnforcementMode(
    _In_ PACCESS_TOKEN Token,
    _In_reads_bytes_(InputLength) PVOID Buffer,
    _In_ ULONG InputLength);

/* ---------------- M3 stage 0: event ring (events.c) ---------------- */
VOID
WfpInitializeEvents(VOID);

VOID
WfpEmitBootEvent(
    _In_ ULONG Index,
    _In_ NTSTATUS Status);

/* device.c: decodes a filter add request and adds the filter (the ioctl and the boot-time store) */
NTSTATUS
WfpAddFilter(
    _In_ HANDLE Session,
    _In_ PWFP_IOCTL_FILTER Encoded,
    _In_ ULONG Length,
    _Out_ PUINT64 Id);

/* boot.c */
NTSTATUS
WfpLoadBootSet(
    _In_ PCWSTR Path,
    _In_ BOOLEAN Armed,
    _Out_opt_ PWFP_IOCTL_BOOT_RESULT Result);

VOID
WfpInitializeBoot(VOID);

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
