/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Which compartment a thread is in, and what happens when something asks
 *              to be moved to one that does not exist
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#define NDIS60 1
#include <kmt_test.h>
#include <ndis.h>
#include "NdisTestExport.h"

/* Network compartments are undocumented: the user-mode sibling SetCurrentThreadCompartmentId is
 * published only as "reserved for future use. Do not use this function", and these kernel exports
 * appear publicly nowhere but crash-dump frames. The shapes below were read off ndis.sys
 * 10.0.26100.10251; the id is the RETURN value of each getter, not an out-parameter.
 *
 * netio.sys imports the thread getter and setter, and tcpip.sys the process getter, so what they
 * answer decides whether those drivers believe they know where a thread's traffic belongs. */
typedef ULONG (NTAPI *PFN_GET_THREAD_COMPARTMENT)(PVOID);
typedef NTSTATUS (NTAPI *PFN_SET_THREAD_COMPARTMENT)(PVOID, ULONG);
typedef ULONG (NTAPI *PFN_GET_PROCESS_COMPARTMENT)(PVOID);
typedef ULONG (NTAPI *PFN_GET_JOB_COMPARTMENT)(PVOID);

#define NDIS_TEST_UNSPECIFIED_COMPARTMENT 0
#define NDIS_TEST_DEFAULT_COMPARTMENT 1
#define NDIS_TEST_ABSENT_COMPARTMENT 7

START_TEST(NdisCompartment)
{
    PFN_GET_THREAD_COMPARTMENT pGetThread = NdisTestFindExport("NdisGetThreadObjectCompartmentId");
    PFN_SET_THREAD_COMPARTMENT pSetThread = NdisTestFindExport("NdisSetThreadObjectCompartmentId");
    PFN_GET_PROCESS_COMPARTMENT pGetProcess = NdisTestFindExport("NdisGetProcessObjectCompartmentId");
    PFN_GET_JOB_COMPARTMENT pGetJob = NdisTestFindExport("NdisGetJobObjectCompartmentId");
    PVOID Thread = PsGetCurrentThread();
    PVOID Process = PsGetCurrentProcess();
    NTSTATUS Status;
    ULONG Id;

    /* Not skips: ndis.sys exports all four and netio.sys and tcpip.sys import them, so absence
     * here is the defect under test rather than a platform difference to step around. */
    ok(pGetThread != NULL, "ndis.sys does not export NdisGetThreadObjectCompartmentId\n");
    ok(pSetThread != NULL, "ndis.sys does not export NdisSetThreadObjectCompartmentId\n");
    ok(pGetProcess != NULL, "ndis.sys does not export NdisGetProcessObjectCompartmentId\n");
    ok(pGetJob != NULL, "ndis.sys does not export NdisGetJobObjectCompartmentId\n");

    if (pGetThread)
    {
        /* One compartment exists, so every thread is in it. A getter that answered
         * UNSPECIFIED would tell netio.sys it does not know where this thread belongs. */
        Id = pGetThread(Thread);
        ok_eq_ulong(Id, (ULONG)NDIS_TEST_DEFAULT_COMPARTMENT);
    }

    if (pGetProcess)
    {
        Id = pGetProcess(Process);
        ok_eq_ulong(Id, (ULONG)NDIS_TEST_DEFAULT_COMPARTMENT);
    }

    if (pGetThread && pSetThread)
    {
        /* Asking for the compartment the thread is already in is not a move, and succeeds. */
        Status = pSetThread(Thread, NDIS_TEST_DEFAULT_COMPARTMENT);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Id = pGetThread(Thread);
        ok_eq_ulong(Id, (ULONG)NDIS_TEST_DEFAULT_COMPARTMENT);

        /* Asking for one that does not exist must FAIL, and must leave the thread where it was.
         * Reporting success here is the dangerous answer: a caller would believe its traffic is
         * isolated in a compartment that was never created. */
        Status = pSetThread(Thread, NDIS_TEST_ABSENT_COMPARTMENT);
        ok(!NT_SUCCESS(Status), "set to an absent compartment returned %lx\n", Status);
        Id = pGetThread(Thread);
        ok_eq_ulong(Id, (ULONG)NDIS_TEST_DEFAULT_COMPARTMENT);

        /* UNSPECIFIED is not a compartment either, and is refused the same way. */
        Status = pSetThread(Thread, NDIS_TEST_UNSPECIFIED_COMPARTMENT);
        ok(!NT_SUCCESS(Status), "set to the unspecified compartment returned %lx\n", Status);
        Id = pGetThread(Thread);
        ok_eq_ulong(Id, (ULONG)NDIS_TEST_DEFAULT_COMPARTMENT);
    }

    /* NOT TESTED, and the export is still provided: NdisGetJobObjectCompartmentId takes a job
     * object, and this test has no portable way to obtain one - a thread need not be in a job at
     * all. Passing NULL would read a job's context on Windows, so a test of it would be a test of
     * whether the machine survives. Its presence is asserted above and nothing more is claimed. */
}
