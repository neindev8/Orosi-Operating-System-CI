/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Runs the self-test of the shared Rust crate inside netio.sys, kernel half
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <kmt_test.h>

#include "netio_rs.h"

/* Exported by netio.sys when it is built with Rust (LIBERNT_NETIO_RUST). 0 = all checks passed. */
DECLSPEC_IMPORT ULONG NetioRsSelfTest(VOID);

static KMT_MESSAGE_HANDLER TestMessageHandler;

static NTSTATUS
TestMessageHandler(
    IN PDEVICE_OBJECT DeviceObject,
    IN ULONG ControlCode,
    IN PVOID Buffer OPTIONAL,
    IN SIZE_T InLength,
    IN OUT PSIZE_T OutLength)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Buffer);
    UNREFERENCED_PARAMETER(InLength);
    UNREFERENCED_PARAMETER(OutLength);

    ok_eq_ulong(KeGetCurrentIrql(), PASSIVE_LEVEL);
    /* The number of the first failed check, see netio_rs lib.rs */
    ok_eq_ulong(NetioRsSelfTest(), 0UL);
    NetioRsTimerWheelTest();
    ok_eq_ulong(KeGetCurrentIrql(), PASSIVE_LEVEL);
    return STATUS_SUCCESS;
}

NTSTATUS
TestEntry(
    IN PDRIVER_OBJECT DriverObject,
    IN PCUNICODE_STRING RegistryPath,
    OUT PCWSTR *DeviceName,
    IN OUT INT *Flags)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);
    UNREFERENCED_PARAMETER(Flags);

    *DeviceName = L"NetioRs";
    KmtRegisterMessageHandler(IOCTL_NETIORS_RUN, NULL, TestMessageHandler);
    return STATUS_SUCCESS;
}

VOID
TestUnload(
    IN PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);

    KmtUnregisterMessageHandler(IOCTL_NETIORS_RUN, NULL, TestMessageHandler);
}
