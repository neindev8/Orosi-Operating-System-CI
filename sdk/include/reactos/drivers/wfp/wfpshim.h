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

/* Who created an endpoint, captured once when it was created (opaque, reference counted) */
typedef struct _WFP_SHIM_IDENTITY *PWFP_SHIM_IDENTITY;

/* A whole IP packet the stack is about to receive or send, for the IP packet layers. Data points
   at the IP header and is valid only during the call. Loopback marks traffic that does not leave
   the machine; Tag names the injection handle when the stack is delivering an injected packet. */
typedef struct _WFP_SHIM_PACKET
{
    BOOLEAN Outbound;
    BOOLEAN Loopback;
    ULONG InterfaceIndex;
    ULONG SubInterfaceIndex;
    ULONG InterfaceType;
    ULONG LocalAddress;
    ULONG RemoteAddress;
    ULONG HeaderSize;
    const VOID *Data;
    ULONG Length;
    WFP_SHIM_TAG Tag;
} WFP_SHIM_PACKET;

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
    PWFP_SHIM_IDENTITY Identity;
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
    PWFP_SHIM_IDENTITY Identity;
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
    PWFP_SHIM_IDENTITY Identity;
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

/* MEASURED on Windows 11 26100 with a probe driver, runs 2 and 3: a network layer send injection of
   a whole packet is accepted with STATUS_SUCCESS and its completion reports STATUS_SUCCESS, even
   when the source address in the packet belongs to no interface of the machine, and the packet is
   classified again on its way out with its own addresses and no flags. So the packet goes to the
   ordinary outbound path with the header it was given, which is what this entry is for; the
   transport entry above cannot serve it, because that one needs an endpoint to send from. */
typedef
NTSTATUS
(NTAPI WFP_SHIM_INJECT_SEND_PACKET)(
    _In_reads_bytes_(Length) const VOID *Packet,
    _In_ ULONG Length,
    _In_ const WFP_SHIM_TAG *Tag,
    _In_ PWFP_SHIM_COMPLETE Complete,
    _In_ PVOID Context);
typedef WFP_SHIM_INJECT_SEND_PACKET *PWFP_SHIM_INJECT_SEND_PACKET;

/* MEASURED on Windows 11 26100, and settled: a receive injection whose packet carries a loopback
   address is refused, on the loopback interface and on a real one alike. Windows accepts the call
   with STATUS_SUCCESS and reports the drop through the completion as STATUS_DATA_NOT_ACCEPTED,
   which is what this stack now does; the refusal itself belongs to the transport lane. The loop a
   callout could otherwise cause is prevented by the injection tag, not by that refusal. The
   measurement, and what was only read out of the code before it, are filed with the rest of the
   evidence for this interface. */

typedef struct _WFP_SHIM_DISPATCH
{
    PWFP_SHIM_INJECT_SEND InjectSend;
    PWFP_SHIM_INJECT_RECEIVE InjectReceive;
    PWFP_SHIM_INJECT_SEND_PACKET InjectSendPacket;
} WFP_SHIM_DISPATCH, *PWFP_SHIM_DISPATCH;

VOID
NTAPI
WfpShimRegister(
    _In_opt_ const WFP_SHIM_DISPATCH *Dispatch);

/* Whether any callout is filtering whole IP packets. The stack asks before it puts a packet into
   one run of bytes for the classify, because that copy is only worth making for a listener. */
BOOLEAN
NTAPI
WfpShimPacketActive(VOID);

/* The stack is about to receive or send this IP packet: FALSE when a callout blocks it. */
BOOLEAN
NTAPI
WfpShimClassifyPacket(
    _In_ const WFP_SHIM_PACKET *Packet);

/* Stream data a callout injects into a TCP connection (FwpsStreamInjectAsync0). Data is valid
   only during the call. The stack copies it, writes it to the connection (Send) or queues it for
   the application after the data already queued, without classifying it again. STATUS_PENDING:
   Complete runs once, from the stack's own thread, with the outcome. Any other status: Complete
   does not run. */
typedef
NTSTATUS
(NTAPI WFP_SHIM_STREAM_INJECT)(
    _In_ ULONG64 EndpointId,
    _In_ BOOLEAN Send,
    _In_reads_bytes_(Length) const VOID *Data,
    _In_ ULONG Length,
    _In_ PWFP_SHIM_COMPLETE Complete,
    _In_ PVOID Context);
typedef WFP_SHIM_STREAM_INJECT *PWFP_SHIM_STREAM_INJECT;

/* FwpsFlowAbort0: abort the TCP connection with this endpoint id, as a TCP abort from its owner
   would, from a worker thread; returns once the abort is queued */
typedef
NTSTATUS
(NTAPI WFP_SHIM_FLOW_ABORT)(
    _In_ ULONG64 EndpointId);
typedef WFP_SHIM_FLOW_ABORT *PWFP_SHIM_FLOW_ABORT;

typedef struct _WFP_SHIM_STREAM_DISPATCH
{
    PWFP_SHIM_STREAM_INJECT StreamInject;
    PWFP_SHIM_FLOW_ABORT FlowAbort;
} WFP_SHIM_STREAM_DISPATCH, *PWFP_SHIM_STREAM_DISPATCH;

VOID
NTAPI
WfpShimRegisterStream(
    _In_opt_ const WFP_SHIM_STREAM_DISPATCH *Dispatch);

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

/* A remote endpoint a callout wrote at ALE_CONNECT_REDIRECT_V4 (host order) */
typedef struct _WFP_SHIM_REDIRECT
{
    BOOLEAN Redirected;
    ULONG RemoteAddress;
    USHORT RemotePort;
} WFP_SHIM_REDIRECT, *PWFP_SHIM_REDIRECT;

/* WfpShimAuthorizeConnect2, for a caller that can send the connection elsewhere: when
   Redirect->Redirected is set, the connection must go to Redirect's remote, and the rest of the
   authorization (and a pended context) is for that remote. */
BOOLEAN
NTAPI
WfpShimAuthorizeConnect3(
    _In_ const WFP_SHIM_FLOW *Flow,
    _Out_ PULONG64 PendHandle,
    _Out_ PWFP_SHIM_REDIRECT Redirect);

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

/* As WfpShimFinishConnectWait, for a caller that can send the connection elsewhere: when a callout
   redirected it from a worker after pending the connect redirect classify, Flow is updated to the
   new remote, which the connect then goes to (as on Windows 11 26100) */
WFP_SHIM_CONNECT_RESULT
NTAPI
WfpShimFinishConnectWait2(
    _Inout_ PWFP_SHIM_FLOW Flow,
    _Inout_ PWFP_SHIM_CONNECT_WAIT Wait);

/* Captures the identity of the current process (image path, primary token, user SID, session)
   at PASSIVE_LEVEL in the creator's context. NULL when it cannot be captured; a classification
   then falls back to looking the process up by id. */
PWFP_SHIM_IDENTITY
NTAPI
WfpShimCaptureIdentity(VOID);

VOID
NTAPI
WfpShimReferenceIdentity(
    _In_ PWFP_SHIM_IDENTITY Identity);

/* Any IRQL up to DISPATCH_LEVEL; NULL is ignored */
VOID
NTAPI
WfpShimDereferenceIdentity(
    _In_opt_ PWFP_SHIM_IDENTITY Identity);

/* The endpoint is being closed: its pended contexts fail closed and wake their waiters */
VOID
NTAPI
WfpShimCancelPended(
    _In_ ULONG64 EndpointId);

#endif
