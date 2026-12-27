/*
 * PROJECT:     LiberNT NetIO driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Private interface between the WFP filter engine and the TCP/IP stack
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#ifndef _WFPSHIM_H_
#define _WFPSHIM_H_

typedef struct _WFP_SHIM_TAG
{
    PVOID Handle;
    PVOID Context;
    PVOID Previous;
} WFP_SHIM_TAG, *PWFP_SHIM_TAG;

typedef struct _WFP_SHIM_DATAGRAM
{
    ULONG64 EndpointId;
    BOOLEAN Outbound;
    BOOLEAN Loopback;
    UCHAR Protocol;
    ULONG LocalAddress;
    ULONG RemoteAddress;
    USHORT LocalPort;
    USHORT RemotePort;
    ULONG InterfaceIndex;
    ULONG InterfaceType;
    HANDLE ProcessId;
    const VOID *IpHeader;
    ULONG IpHeaderSize;
    const VOID *TransportHeader;
    ULONG TransportHeaderSize;
    const VOID *Data;
    ULONG DataLength;
    WFP_SHIM_TAG Tag;
} WFP_SHIM_DATAGRAM, *PWFP_SHIM_DATAGRAM;

#define WFP_SHIM_STREAM_SEND       0x1
#define WFP_SHIM_STREAM_PUSH       0x2
#define WFP_SHIM_STREAM_DISCONNECT 0x4

typedef struct _WFP_SHIM_FLOW
{
    ULONG64 EndpointId;
    BOOLEAN Outbound;
    BOOLEAN Loopback;
    UCHAR Protocol;
    ULONG LocalAddress;
    ULONG RemoteAddress;
    USHORT LocalPort;
    USHORT RemotePort;
    ULONG InterfaceType;
    HANDLE ProcessId;
    ULONG InterfaceIndex;
} WFP_SHIM_FLOW, *PWFP_SHIM_FLOW;

typedef struct _WFP_SHIM_ENDPOINT
{
    ULONG64 EndpointId;
    BOOLEAN WildcardAddress;
    BOOLEAN WildcardPort;
    BOOLEAN Raw;
    UCHAR Protocol;
    ULONG LocalAddress;
    USHORT LocalPort;
    ULONG InterfaceType;
    HANDLE ProcessId;
} WFP_SHIM_ENDPOINT, *PWFP_SHIM_ENDPOINT;

typedef
VOID
(NTAPI WFP_SHIM_COMPLETE)(
    _In_ PVOID Context,
    _In_ NTSTATUS Status);
typedef WFP_SHIM_COMPLETE *PWFP_SHIM_COMPLETE;

typedef
NTSTATUS
(NTAPI WFP_SHIM_INJECT_SEND)(
    _In_ ULONG64 EndpointId,
    _In_ ULONG RemoteAddress,
    _In_reads_bytes_(Length) const VOID *Datagram,
    _In_ ULONG Length,
    _In_ const WFP_SHIM_TAG *Tag,
    _In_ PWFP_SHIM_COMPLETE Complete,
    _In_ PVOID Context);
typedef WFP_SHIM_INJECT_SEND *PWFP_SHIM_INJECT_SEND;

typedef
NTSTATUS
(NTAPI WFP_SHIM_INJECT_RECEIVE)(
    _In_ ULONG InterfaceIndex,
    _In_reads_bytes_(Length) const VOID *Packet,
    _In_ ULONG Length,
    _In_ const WFP_SHIM_TAG *Tag,
    _In_ PWFP_SHIM_COMPLETE Complete,
    _In_ PVOID Context);
typedef WFP_SHIM_INJECT_RECEIVE *PWFP_SHIM_INJECT_RECEIVE;

typedef struct _WFP_SHIM_DISPATCH
{
    PWFP_SHIM_INJECT_SEND InjectSend;
    PWFP_SHIM_INJECT_RECEIVE InjectReceive;
} WFP_SHIM_DISPATCH, *PWFP_SHIM_DISPATCH;

VOID
NTAPI
WfpShimRegister(
    _In_opt_ const WFP_SHIM_DISPATCH *Dispatch);

BOOLEAN
NTAPI
WfpShimDatagramActive(VOID);

BOOLEAN
NTAPI
WfpShimClassifyDatagram(
    _In_ const WFP_SHIM_DATAGRAM *Datagram);

BOOLEAN
NTAPI
WfpShimStreamActive(VOID);

BOOLEAN
NTAPI
WfpShimEstablishFlow(
    _In_ const WFP_SHIM_FLOW *Flow);

BOOLEAN
NTAPI
WfpShimClassifyStream(
    _In_ ULONG64 EndpointId,
    _In_ ULONG StreamFlags,
    _In_reads_bytes_opt_(Length) const VOID *Data,
    _In_ ULONG Length);

BOOLEAN
NTAPI
WfpShimAuthorizeBind(
    _In_ const WFP_SHIM_ENDPOINT *Endpoint);

BOOLEAN
NTAPI
WfpShimAuthorizeListen(
    _In_ const WFP_SHIM_ENDPOINT *Endpoint);

BOOLEAN
NTAPI
WfpShimAuthorizeConnection(
    _In_ const WFP_SHIM_FLOW *Flow);

VOID
NTAPI
WfpShimEndpointClosed(
    _In_ ULONG64 EndpointId);

/* Outbound connect that may be pended by a callout: returns FALSE with *PendHandle set when a
   callout pended the verdict; the caller then starts an asynchronous wait with
   WfpShimBeginConnectWait. */
BOOLEAN
NTAPI
WfpShimAuthorizeConnect2(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Out_ PULONG64 PendHandle);

typedef VOID (NTAPI *PWFP_SHIM_PEND_NOTIFY)(_In_ PVOID Context);

/* A waiter on a pended context. Notify NULL: Event is signalled. Otherwise Notify(Context) runs
   once, at DISPATCH_LEVEL with a WFP spin lock held, when the outcome is ready; it may only queue
   work (for example IoQueueWorkItem). */
typedef struct _WFP_SHIM_PEND_WAITER
{
    KEVENT Event;
    PWFP_SHIM_PEND_NOTIFY Notify;
    PVOID Context;
} WFP_SHIM_PEND_WAITER, *PWFP_SHIM_PEND_WAITER;

/* Caller-owned state of an asynchronous wait for a pended connect */
typedef struct _WFP_SHIM_CONNECT_WAIT
{
    WFP_SHIM_PEND_WAITER Waiter;
    ULONG64 Handle;
    ULONG Repends;
} WFP_SHIM_CONNECT_WAIT, *PWFP_SHIM_CONNECT_WAIT;

typedef enum _WFP_SHIM_CONNECT_RESULT
{
    WfpShimConnectPermit,
    WfpShimConnectBlock,
    WfpShimConnectPending    /* pended again on reauthorization: Notify runs once more */
} WFP_SHIM_CONNECT_RESULT;

/* Starts waiting for a pended connect without blocking the caller. The caller sets
   Wait->Waiter.Notify and Wait->Waiter.Context first. TRUE: Notify runs exactly once, possibly
   before this returns, and the caller then calls WfpShimFinishConnectWait. FALSE: nothing will
   run and the connect must fail closed. */
BOOLEAN
NTAPI
WfpShimBeginConnectWait(
    _In_ ULONG64 PendHandle,
    _Inout_ PWFP_SHIM_CONNECT_WAIT Wait);

/* After Notify, at PASSIVE_LEVEL with no locks held: applies the verdict, reauthorizing when the
   callout asks for it. On WfpShimConnectPending the wait goes on with the same storage. */
WFP_SHIM_CONNECT_RESULT
NTAPI
WfpShimFinishConnectWait(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Inout_ PWFP_SHIM_CONNECT_WAIT Wait);

/* The endpoint is being closed: its pended contexts fail closed and wake their waiters */
VOID
NTAPI
WfpShimCancelPended(
    _In_ ULONG64 EndpointId);

#endif
