/*
 * PROJECT:     LiberNT NDIS library
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Which network compartment a thread, process or job is in
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include "ndis6_internal.h"

/*
 * Compartments are undocumented: the user-mode sibling SetCurrentThreadCompartmentId is published
 * only as "reserved for future use. Do not use this function", and these kernel calls appear
 * publicly nowhere but crash-dump frames. The shapes here were read off ndis.sys 10.0.26100.10251,
 * where each getter RETURNS the id rather than writing it through a pointer.
 *
 * netio.sys imports the thread getter and setter; tcpip.sys also imports the process getter.
 *
 * This system has exactly one compartment, and none of these calls needs to look at the object it
 * is given to say so - which is also why none of them dereferences it.
 */

#ifdef NDIS_IF_NO_RUST

/* Without the crate there is no policy to apply, so the getters say UNSPECIFIED - "I do not know
 * where this belongs" - rather than naming a compartment they cannot vouch for. */
COMPARTMENT_ID
NTAPI
NdisGetThreadObjectCompartmentId(
    _In_ PETHREAD Thread)
{
    UNREFERENCED_PARAMETER(Thread);

    return (COMPARTMENT_ID)0;
}

NTSTATUS
NTAPI
NdisSetThreadObjectCompartmentId(
    _In_ PETHREAD Thread,
    _In_ COMPARTMENT_ID CompartmentId)
{
    UNREFERENCED_PARAMETER(Thread);
    UNREFERENCED_PARAMETER(CompartmentId);

    return STATUS_NOT_SUPPORTED;
}

COMPARTMENT_ID
NTAPI
NdisGetProcessObjectCompartmentId(
    _In_ PEPROCESS Process)
{
    UNREFERENCED_PARAMETER(Process);

    return (COMPARTMENT_ID)0;
}

COMPARTMENT_ID
NTAPI
NdisGetJobObjectCompartmentId(
    _In_ PVOID Job)
{
    UNREFERENCED_PARAMETER(Job);

    return (COMPARTMENT_ID)0;
}

#else

UINT32
__cdecl
NdisRsCompartmentCurrentId(VOID);

INT32
__cdecl
NdisRsCompartmentSetVerdict(
    _In_ UINT32 Requested);

/* Every thread is in the one compartment this system has. */
COMPARTMENT_ID
NTAPI
NdisGetThreadObjectCompartmentId(
    _In_ PETHREAD Thread)
{
    UNREFERENCED_PARAMETER(Thread);

    return (COMPARTMENT_ID)NdisRsCompartmentCurrentId();
}

/*
 * A request to move a thread into a compartment.
 *
 * Only the compartment that exists can be asked for, and asking for it is not a move. Anything
 * else is refused, and refusing is the whole point: a caller told SUCCESS for a compartment that
 * was never created would believe its traffic is isolated while nothing isolates it, and nothing
 * here would ever tell it otherwise. The refusal status is ours, not measured - Windows's code for
 * an absent compartment has not been read off a running system - so it is interim.
 */
NTSTATUS
NTAPI
NdisSetThreadObjectCompartmentId(
    _In_ PETHREAD Thread,
    _In_ COMPARTMENT_ID CompartmentId)
{
    UNREFERENCED_PARAMETER(Thread);

    return (NTSTATUS)NdisRsCompartmentSetVerdict((UINT32)CompartmentId);
}

COMPARTMENT_ID
NTAPI
NdisGetProcessObjectCompartmentId(
    _In_ PEPROCESS Process)
{
    UNREFERENCED_PARAMETER(Process);

    return (COMPARTMENT_ID)NdisRsCompartmentCurrentId();
}

/*
 * On Windows this reads the job's own compartment context, and the process getter delegates to it
 * when a process has a job. Here there is one compartment, so a job is in it like everything else.
 * The argument is typed PVOID because the DDK headers we build against do not declare PEJOB.
 */
COMPARTMENT_ID
NTAPI
NdisGetJobObjectCompartmentId(
    _In_ PVOID Job)
{
    UNREFERENCED_PARAMETER(Job);

    return (COMPARTMENT_ID)NdisRsCompartmentCurrentId();
}

#endif /* NDIS_IF_NO_RUST */
