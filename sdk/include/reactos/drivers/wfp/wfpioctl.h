/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Private management interface between fwpuclnt.dll and the WFP filter engine
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#ifndef _WFPIOCTL_H_
#define _WFPIOCTL_H_

#define WFP_ENGINE_DEVICE_NAME     L"\\Device\\WfpEngine"
#define WFP_ENGINE_SYMLINK_NAME    L"\\DosDevices\\WfpEngine"
#define WFP_ENGINE_WIN32_NAME      L"\\\\.\\WfpEngine"

/* Codes that change engine state need a handle opened for writing; the others need read access.
   The I/O manager enforces this before the engine sees the request. */
#define WFP_IOCTL_READ(Function)  CTL_CODE(FILE_DEVICE_NETWORK, 0x900 + (Function), METHOD_BUFFERED, FILE_READ_ACCESS)
#define WFP_IOCTL_WRITE(Function) CTL_CODE(FILE_DEVICE_NETWORK, 0x900 + (Function), METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define IOCTL_WFP_OPEN                WFP_IOCTL_READ(0)
#define IOCTL_WFP_TRANSACTION_BEGIN   WFP_IOCTL_WRITE(1)
#define IOCTL_WFP_TRANSACTION_COMMIT  WFP_IOCTL_WRITE(2)
#define IOCTL_WFP_TRANSACTION_ABORT   WFP_IOCTL_WRITE(3)
#define IOCTL_WFP_PROVIDER_ADD        WFP_IOCTL_WRITE(4)
#define IOCTL_WFP_PROVIDER_DELETE     WFP_IOCTL_WRITE(5)
#define IOCTL_WFP_SUBLAYER_ADD        WFP_IOCTL_WRITE(6)
#define IOCTL_WFP_SUBLAYER_DELETE     WFP_IOCTL_WRITE(7)
#define IOCTL_WFP_CALLOUT_ADD         WFP_IOCTL_WRITE(8)
#define IOCTL_WFP_CALLOUT_DELETE_KEY  WFP_IOCTL_WRITE(9)
#define IOCTL_WFP_CALLOUT_DELETE_ID   WFP_IOCTL_WRITE(10)
#define IOCTL_WFP_FILTER_ADD          WFP_IOCTL_WRITE(11)
#define IOCTL_WFP_FILTER_DELETE_KEY   WFP_IOCTL_WRITE(12)
#define IOCTL_WFP_FILTER_DELETE_ID    WFP_IOCTL_WRITE(13)

#define IOCTL_WFP_PROVIDER_GET_KEY    WFP_IOCTL_READ(21)
#define IOCTL_WFP_SUBLAYER_GET_KEY    WFP_IOCTL_READ(22)
#define WFP_QUERY_MAX_BYTES 65536
#define IOCTL_WFP_ENUM_OPEN           WFP_IOCTL_READ(23)
#define IOCTL_WFP_ENUM_NEXT           WFP_IOCTL_READ(24)
#define IOCTL_WFP_ENUM_CLOSE          WFP_IOCTL_READ(25)
#define IOCTL_WFP_SA_CREATE           WFP_IOCTL_WRITE(26)
#define IOCTL_WFP_SA_DELETE           WFP_IOCTL_WRITE(27)
#define IOCTL_WFP_SA_QUERY            WFP_IOCTL_READ(28)
#define IOCTL_WFP_CONTEXT_ADD         WFP_IOCTL_WRITE(29)
#define IOCTL_WFP_CONTEXT_GET_ID      WFP_IOCTL_READ(30)
#define IOCTL_WFP_CONTEXT_DELETE_ID   WFP_IOCTL_WRITE(31)
#define IOCTL_WFP_BFE_CLAIM           WFP_IOCTL_WRITE(32)
#define IOCTL_WFP_BFE_READY           WFP_IOCTL_WRITE(33)
#define IOCTL_WFP_CALLOUT_GET_KEY     WFP_IOCTL_READ(34)
#define IOCTL_WFP_CALLOUT_GET_ID      WFP_IOCTL_READ(35)
#define IOCTL_WFP_FILTER_GET_KEY      WFP_IOCTL_READ(36)
#define IOCTL_WFP_FILTER_GET_ID       WFP_IOCTL_READ(37)
#define IOCTL_WFP_ADD_WITH_DATA       WFP_IOCTL_WRITE(38)

typedef struct _WFP_IOCTL_ADD
{
    ULONG Code;
    ULONG ObjectBytes;
    ULONG StringBytes[3];
    ULONG DataBytes;
} WFP_IOCTL_ADD;

typedef struct _WFP_IOCTL_SA_TRAFFIC
{
    UINT64 FilterId;
    ULONG Version;
    USHORT RemotePort;
    USHORT Reserved;
    UCHAR Local[16];
    UCHAR Remote[16];
} WFP_IOCTL_SA_TRAFFIC;
#define WFP_ENUM_PAGE_LIMIT 32
#define WFP_SA_SESSION_LIMIT 64

typedef struct _WFP_IOCTL_CURSOR
{
    UINT64 Id;
    ULONG Kind;
    ULONG Requested;
    ULONG HasProvider;
    GUID Provider;
} WFP_IOCTL_CURSOR;

typedef struct _WFP_IOCTL_SA_SUBNET
{
    ULONG Family;
    ULONG Prefix;
    UCHAR Address[16];
} WFP_IOCTL_SA_SUBNET;

typedef struct _WFP_IOCTL_SA_OPEN
{
    WFP_IOCTL_CURSOR Cursor;
    WFP_IOCTL_SA_SUBNET Local;
    WFP_IOCTL_SA_SUBNET Remote;
} WFP_IOCTL_SA_OPEN;

typedef struct _WFP_IOCTL_PAGE
{
    ULONG Count;
    ULONG Length[WFP_ENUM_PAGE_LIMIT];
    ULONG Reserved;
} WFP_IOCTL_PAGE;

typedef struct _WFP_IOCTL_QUERY_RESULT
{
    GUID Key;
    GUID ProviderKey;
    ULONG Flags;
    USHORT Weight;
    USHORT HasProvider;
    ULONG StringBytes[3];
    ULONG DataBytes;
} WFP_IOCTL_QUERY_RESULT, *PWFP_IOCTL_QUERY_RESULT;

typedef struct _WFP_IOCTL_CALLOUT_OPEN
{
    WFP_IOCTL_CURSOR Cursor;
    GUID Layer;
} WFP_IOCTL_CALLOUT_OPEN;

typedef struct _WFP_IOCTL_CALLOUT_RESULT
{
    WFP_IOCTL_QUERY_RESULT Object;
    GUID Layer;
    UINT32 Id;
} WFP_IOCTL_CALLOUT_RESULT;

typedef struct _WFP_IOCTL_OPEN
{
    ULONG Flags;
    ULONG TransactionTimeout;
} WFP_IOCTL_OPEN, *PWFP_IOCTL_OPEN;

typedef struct _WFP_IOCTL_OBJECT
{
    GUID Key;
    GUID ProviderKey;
    GUID LayerKey;
    ULONG Flags;
    USHORT Weight;
    BOOLEAN HasProvider;
} WFP_IOCTL_OBJECT, *PWFP_IOCTL_OBJECT;

typedef struct _WFP_IOCTL_VALUE
{
    ULONG Type;
    ULONG Size;
    ULONG Offset;
    ULONG64 Number;
} WFP_IOCTL_VALUE, *PWFP_IOCTL_VALUE;

typedef struct _WFP_IOCTL_CONDITION
{
    GUID FieldKey;
    ULONG MatchType;
    WFP_IOCTL_VALUE Value;
    WFP_IOCTL_VALUE High;
} WFP_IOCTL_CONDITION, *PWFP_IOCTL_CONDITION;

typedef struct _WFP_IOCTL_FILTER
{
    GUID FilterKey;
    GUID ProviderKey;
    GUID LayerKey;
    GUID SubLayerKey;
    GUID ActionKey;
    ULONG Flags;
    ULONG ActionType;
    ULONG WeightType;
    ULONG ConditionCount;
    ULONG64 Weight;
    ULONG64 RawContext;
    BOOLEAN HasProvider;
    WFP_IOCTL_CONDITION Conditions[ANYSIZE_ARRAY];
} WFP_IOCTL_FILTER, *PWFP_IOCTL_FILTER;

typedef struct _WFP_IOCTL_FILTER_RESULT
{
    UINT64 Id;
    ULONG FilterBytes;
    ULONG Reserved;
    WFP_IOCTL_FILTER Filter;
} WFP_IOCTL_FILTER_RESULT;

typedef struct _WFP_IOCTL_FILTER_OPEN
{
    WFP_IOCTL_CURSOR Cursor;
    ULONG EnumType;
    ULONG ActionMask;
    ULONG Flags;
    ULONG HasCallout;
    WFP_IOCTL_FILTER Match;
} WFP_IOCTL_FILTER_OPEN;


/* ---------------- M3 stage 0: enforcement mode + event ring ----------------
 * These are additive; filters/callouts/sessions above are unchanged. The enums and
 * structs are plain C so fwpuclnt.dll and the wfpmode.exe lab helper share them. */

typedef enum _WFP_ENFORCEMENT_MODE
{
    WfpModeOff = 0,  /* shim forces permit; classify still runs for counters/events */
    WfpModeOn  = 1   /* verdicts enforced */
} WFP_ENFORCEMENT_MODE;

#define IOCTL_WFP_SET_MODE    WFP_IOCTL_WRITE(14)  /* in: WFP_IOCTL_SET_MODE; LocalSystem only, audited */
#define IOCTL_WFP_EVENT_ENUM  WFP_IOCTL_READ(15)  /* out: WFP_IOCTL_EVENT_HEADER + WFP_IOCTL_EVENT[] */

typedef struct _WFP_IOCTL_SET_MODE
{
    ULONG Mode;   /* WFP_ENFORCEMENT_MODE */
} WFP_IOCTL_SET_MODE, *PWFP_IOCTL_SET_MODE;

typedef enum _WFP_EVENT_TYPE
{
    WfpEventClassifyPermit = 0,  /* a filter permitted (deciding filterId) */
    WfpEventClassifyBlock  = 1,  /* a filter blocked; enforced iff mode On */
    WfpEventClassifyError  = 2,  /* classification FAILED (pool/flow) - not a no-match */
    WfpEventWouldBlock     = 3,  /* mode Off let a block verdict through (A/B visibility) */
    WfpEventModeChange     = 4,  /* audit: set-mode attempt (Status = success/denied) */
    WfpEventBootStore      = 5   /* a boot-time store value skipped (FilterId = index, Status = why) */
} WFP_EVENT_TYPE;

#define WFP_EVENT_IMAGE_MAX 64

typedef struct _WFP_IOCTL_EVENT
{
    ULONG64 Sequence;      /* monotonic; a gap means events were dropped */
    ULONG64 Timestamp;     /* system time, 100 ns units */
    ULONG   Type;          /* WFP_EVENT_TYPE */
    ULONG   Mode;          /* enforcement mode in force when recorded */
    ULONG   LayerId;
    ULONG   ProcessId;     /* process current when recorded; at DISPATCH_LEVEL not the owner of the flow */
    ULONG64 FilterId;      /* deciding filter, or 0 */
    LONG    Status;        /* NTSTATUS for error / mode-change events, else 0 */
    ULONG   LocalAddress;  /* IPv4, host order; 0 for non-classify events */
    ULONG   RemoteAddress;
    USHORT  LocalPort;
    USHORT  RemotePort;
    UCHAR   Protocol;
    UCHAR   Direction;     /* 0 inbound, 1 outbound */
    USHORT  Reserved;
    WCHAR   Image[WFP_EVENT_IMAGE_MAX];  /* image basename for a mode-change audit */
} WFP_IOCTL_EVENT, *PWFP_IOCTL_EVENT;

typedef struct _WFP_IOCTL_EVENT_HEADER
{
    ULONG64 Dropped;       /* events overwritten before they were read */
    ULONG64 NextSequence;  /* sequence of the next event to be produced */
    ULONG   Count;         /* WFP_IOCTL_EVENT records that follow in this buffer */
    ULONG   Reserved;
} WFP_IOCTL_EVENT_HEADER, *PWFP_IOCTL_EVENT_HEADER;

#define IOCTL_WFP_FILTER_GET_STATS  WFP_IOCTL_READ(16)  /* in: UINT64 filterId; out: WFP_IOCTL_FILTER_STATS */
#define IOCTL_WFP_GET_MODE          WFP_IOCTL_READ(17)  /* out: ULONG current WFP_ENFORCEMENT_MODE */

/* ---------------- Boot-time filters (M3 s3.3, s14 A3-A5) ----------------
 * netio loads the boot-time store (written only by the BFE service) at boot. Test images
 * (WFP_TEST_HOOKS) also have a control that reloads it from the test store, with the
 * firewall state given by the caller; other images reject it (STATUS_INVALID_DEVICE_REQUEST). */
#define IOCTL_WFP_TEST_BOOT_RELOAD  WFP_IOCTL_WRITE(18)  /* in: WFP_IOCTL_BOOT_RELOAD; out: WFP_IOCTL_BOOT_RESULT */

/* Pend controls of test images (WFP_TEST_HOOKS); other images reject them
 * (STATUS_INVALID_DEVICE_REQUEST). PEND_USED reads how many pend contexts are in use. A nonzero
 * CANCEL_AFTER_CALLOUT arms a one-shot cancel: the next time a callout returns with a classify
 * context that has a pend handle, the contexts of that endpoint are cancelled before the engine
 * reads whether the callout pended, as when the endpoint closes at that moment. */
#define IOCTL_WFP_TEST_PEND_USED            WFP_IOCTL_READ(19)   /* out: ULONG */
#define IOCTL_WFP_TEST_CANCEL_AFTER_CALLOUT WFP_IOCTL_WRITE(20)  /* in: ULONG armed */

#define WFP_BOOT_STORE_KEY \
    L"SYSTEM\\CurrentControlSet\\Services\\BFE\\Parameters\\Policy\\BootTime"
#define WFP_BOOT_TEST_STORE_KEY \
    L"SYSTEM\\CurrentControlSet\\Services\\BFE\\Parameters\\Policy\\BootTimeTest"

/* Boot-time object keys: 0 is the boot sublayer, 1-6 the filters of the synthetic boot set */
#define WFP_BOOT_GUID(n) { 0x6f1c0b2e, 0x4d3a, 0x4b8e, { 0x9a, 0x51, 0x3e, 0x2c, 0x7d, 0x40, 0xb1, (n) } }

#define WFP_BOOT_NOTHING    0  /* no store, or an unusable one without the firewall enabled */
#define WFP_BOOT_KEEP       1  /* the filters the store yielded */
#define WFP_BOOT_SYNTHETIC  2  /* an unusable store with the firewall enabled: the synthetic set */

typedef struct _WFP_IOCTL_BOOT_RELOAD
{
    ULONG Armed;     /* the firewall is enabled in some profile */
} WFP_IOCTL_BOOT_RELOAD, *PWFP_IOCTL_BOOT_RELOAD;

typedef struct _WFP_IOCTL_BOOT_RESULT
{
    ULONG Outcome;   /* WFP_BOOT_* */
    ULONG Values;    /* store values examined */
    ULONG Admitted;  /* of those, filters added */
    ULONG Refused;   /* of those, values skipped */
    ULONG Loaded;    /* filters the boot set holds now */
} WFP_IOCTL_BOOT_RESULT, *PWFP_IOCTL_BOOT_RESULT;

typedef struct _WFP_IOCTL_FILTER_STATS
{
    ULONG64 FilterId;
    ULONG64 Hits;       /* classify hits accumulated since the filter was added */
    ULONG   LayerId;
    ULONG   Reserved;
} WFP_IOCTL_FILTER_STATS, *PWFP_IOCTL_FILTER_STATS;

#endif
