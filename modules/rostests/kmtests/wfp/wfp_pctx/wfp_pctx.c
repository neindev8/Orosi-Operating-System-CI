/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform provider context store test
 *              (FwpmProviderContextAdd3, FwpmProviderContextGetById0,
 *              FwpmProviderContextDeleteById0), kernel side
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <kmt_test.h>
#include <ndis.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>

#define NDEBUG
#include <debug.h>

#include "wfp_pctx.h"

DEFINE_GUID(WFPPCTX_CONTEXT1, 0x3f71b9a2, 0x5c08, 0x4ade, 0x8b, 0x26, 0x17, 0xe0, 0x94, 0x3d, 0x6c, 0x01);
DEFINE_GUID(WFPPCTX_CONTEXT2, 0x3f71b9a2, 0x5c08, 0x4ade, 0x8b, 0x26, 0x17, 0xe0, 0x94, 0x3d, 0x6c, 0x02);
DEFINE_GUID(WFPPCTX_CONTEXT3, 0x3f71b9a2, 0x5c08, 0x4ade, 0x8b, 0x26, 0x17, 0xe0, 0x94, 0x3d, 0x6c, 0x03);

static KMT_MESSAGE_HANDLER TestMessageHandler;

/* Thirteen bytes, deliberately not a round number and deliberately holding a zero, a high bit and a
 * trailing 0xFF: a store that keeps the blob as a string, or that rounds its length up to a pointer
 * boundary, gives itself away on the read back. */
static const UINT8 ContextBlob[13] =
{
    0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF, 0x42, 0x00, 0xA5, 0x5A, 0x10, 0x20, 0xFF
};

/* An id the engine cannot have handed out. Windows 11 26100 allocates these from 2^63 upwards and
 * never reuses one; this stack starts at 1. Kept clear of both. */
#define WFPPCTX_ID_NEVER_ISSUED 0x4000000000000123ULL

/* A value no engine writes, so the test can tell "left alone" from "set to something". */
#define WFPPCTX_POISON          0xCCCCCCCCCCCCCCCCULL

static
VOID
WfpPctxFillGeneral(
    _Out_ FWPM_PROVIDER_CONTEXT3 *Context,
    _In_ const GUID *Key,
    _In_opt_ FWP_BYTE_BLOB *Blob)
{
    RtlZeroMemory(Context, sizeof(*Context));
    Context->providerContextKey = *Key;
    Context->type = FWPM_GENERAL_CONTEXT;
    Context->dataBuffer = Blob;
}

static
VOID
TestDeleteUnknownId(
    _In_ HANDLE Engine)
{
    NTSTATUS Status;

    /* Measured on Windows 11 26100: deleting an id that names no context fails with
     * FWP_E_PROVIDER_CONTEXT_NOT_FOUND. Measured for 0, for all ones, and for an id inside the range
     * the engine allocates from but has not reached - every one the same status.
     *
     * This stack returns STATUS_SUCCESS for any id at all, because the delete ignores its id
     * argument entirely: a caller is told a context is gone when none was ever stored. */
    Status = FwpmProviderContextDeleteById0(Engine, 0);
    ok_eq_hex(Status, STATUS_FWP_PROVIDER_CONTEXT_NOT_FOUND);

    Status = FwpmProviderContextDeleteById0(Engine, 0xFFFFFFFFFFFFFFFFULL);
    ok_eq_hex(Status, STATUS_FWP_PROVIDER_CONTEXT_NOT_FOUND);

    Status = FwpmProviderContextDeleteById0(Engine, WFPPCTX_ID_NEVER_ISSUED);
    ok_eq_hex(Status, STATUS_FWP_PROVIDER_CONTEXT_NOT_FOUND);
}

static
VOID
TestAddDuplicateKey(
    _In_ HANDLE Engine,
    _Out_ UINT64 *Id)
{
    FWPM_PROVIDER_CONTEXT3 Context;
    FWP_BYTE_BLOB Blob;
    UINT64 Again = WFPPCTX_POISON;
    NTSTATUS Status;

    *Id = 0;
    Blob.size = sizeof(ContextBlob);
    Blob.data = (UINT8 *)ContextBlob;
    WfpPctxFillGeneral(&Context, &WFPPCTX_CONTEXT1, &Blob);

    Status = FwpmProviderContextAdd3(Engine, &Context, NULL, Id);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        return;
    }
    ok(*Id != 0, "the engine handed out id 0, which it must not use\n");

    /* Measured: a second context under a key already present fails with FWP_E_ALREADY_EXISTS, and
     * the id output is left alone.
     *
     * This stack has no store, so the key is never looked at and the second add succeeds with a
     * fresh id: two contexts then answer to one key. */
    Status = FwpmProviderContextAdd3(Engine, &Context, NULL, &Again);
    ok_eq_hex(Status, STATUS_FWP_ALREADY_EXISTS);
    ok_eq_hex64(Again, WFPPCTX_POISON);
}

static
VOID
TestBadDataBuffer(
    _In_ HANDLE Engine,
    _Out_ UINT64 *EmptyId)
{
    FWPM_PROVIDER_CONTEXT3 Context;
    FWP_BYTE_BLOB Empty;
    UINT64 Id = WFPPCTX_POISON;
    NTSTATUS Status;

    *EmptyId = 0;

    /* Measured on Windows 11 26100: a general context with no dataBuffer at all is refused with
     * FWP_E_NULL_POINTER - the same status as a NULL IPsec policy, NOT INVALID_PARAMETER - and the
     * id output is left alone. This stack accepts it and reports success. */
    WfpPctxFillGeneral(&Context, &WFPPCTX_CONTEXT2, NULL);
    Status = FwpmProviderContextAdd3(Engine, &Context, NULL, &Id);
    ok_eq_hex(Status, STATUS_FWP_NULL_POINTER);
    ok_eq_hex64(Id, WFPPCTX_POISON);

    /* Measured: a zero-length blob is a value, not an absence. The add succeeds and the empty blob
     * IS stored, whether or not data was NULL on the way in. */
    Empty.size = 0;
    Empty.data = NULL;
    WfpPctxFillGeneral(&Context, &WFPPCTX_CONTEXT2, &Empty);
    Status = FwpmProviderContextAdd3(Engine, &Context, NULL, EmptyId);
    ok_eq_hex(Status, STATUS_SUCCESS);

    /* A size with no data behind it is NOT validated on the measured system: for a kernel caller
     * it faults inside the add, so there is no status there to match and refusing it is a value
     * this stack chooses rather than one it copies. Not asserted for that reason. */
}

static
VOID
TestHugeBlob(
    _In_ HANDLE Engine)
{
    FWPM_PROVIDER_CONTEXT3 Context;
    FWP_BYTE_BLOB Huge;
    UINT64 Id = WFPPCTX_POISON;
    NTSTATUS Status;

    /* A size the caller chooses, close to MAXULONG, with a real but tiny buffer behind it. The
     * engine adds this size to its own header and to the management block before allocating, and
     * SIZE_T is four bytes on a 32-bit kernel, so an unchecked sum wraps and hands back a block far
     * smaller than the copy that follows fills. The caller picks that length, which makes it a pool
     * overflow reachable from user mode rather than a failed allocation.
     *
     * The refusal is asserted, not which refusal: a 32-bit kernel rejects the arithmetic, while a
     * 64-bit one computes the sum correctly and simply cannot satisfy a four-gigabyte nonpaged
     * request. Both are refusals. Only a success - or a machine that does not come back - is wrong,
     * and a machine that does not come back is the thing this case exists to notice. */
    Huge.size = 0xFFFFFF00;
    Huge.data = (UINT8 *)ContextBlob;
    WfpPctxFillGeneral(&Context, &WFPPCTX_CONTEXT3, &Huge);
    Status = FwpmProviderContextAdd3(Engine, &Context, NULL, &Id);
    ok(!NT_SUCCESS(Status),
       "a blob of 0x%lx bytes was accepted: 0x%08lx\n", (ULONG)Huge.size, Status);
    ok_eq_hex64(Id, WFPPCTX_POISON);
}

static
VOID
TestReadBack(
    _In_ HANDLE Engine,
    _In_ UINT64 Id,
    _In_ UINT64 EmptyId)
{
    FWPM_PROVIDER_CONTEXT0 *Read = (FWPM_PROVIDER_CONTEXT0 *)(ULONG_PTR)WFPPCTX_POISON;
    NTSTATUS Status;

    /* Measured: a read for an id that names nothing fails with the same status as the delete, and
     * LEAVES the caller pointer alone rather than clearing it.
     *
     * Everything below this line is unreachable at the base of this series: there
     * FwpmProviderContextGetById0 is a raising spec stub, so the call takes an unhandled
     * EXCEPTION_WINE_STUB and the machine goes down here. On the red leg that is the finding, not a
     * lost leg, and it is why every check that can report a wrong answer is ordered above it. */
    Status = FwpmProviderContextGetById0(Engine, WFPPCTX_ID_NEVER_ISSUED, &Read);
    ok_eq_hex(Status, STATUS_FWP_PROVIDER_CONTEXT_NOT_FOUND);
    ok_eq_pointer((PVOID)Read, (PVOID)(ULONG_PTR)WFPPCTX_POISON);

    if (Id == 0)
    {
        return;
    }

    Read = NULL;
    Status = FwpmProviderContextGetById0(Engine, Id, &Read);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status) && (Read != NULL))
    {
        ok_eq_uint(Read->type, FWPM_GENERAL_CONTEXT);
        ok_eq_hex64(Read->providerContextId, Id);
        ok(Read->dataBuffer != NULL, "the general context came back with no dataBuffer\n");
        if (Read->dataBuffer != NULL)
        {
            ok_eq_ulong(Read->dataBuffer->size, (ULONG)sizeof(ContextBlob));
            if (Read->dataBuffer->size == sizeof(ContextBlob))
            {
                ok(RtlCompareMemory(Read->dataBuffer->data, ContextBlob, sizeof(ContextBlob)) ==
                       sizeof(ContextBlob),
                   "the blob did not come back byte for byte\n");
            }
        }
        FwpmFreeMemory0((PVOID *)&Read);
    }

    /* The empty blob reads back as a dataBuffer that is present, with size 0 and data NULL. */
    if (EmptyId != 0)
    {
        Read = NULL;
        Status = FwpmProviderContextGetById0(Engine, EmptyId, &Read);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status) && (Read != NULL))
        {
            ok_eq_uint(Read->type, FWPM_GENERAL_CONTEXT);
            ok(Read->dataBuffer != NULL, "the empty blob came back as no dataBuffer at all\n");
            if (Read->dataBuffer != NULL)
            {
                ok_eq_ulong(Read->dataBuffer->size, 0UL);
                ok_eq_pointer(Read->dataBuffer->data, NULL);
            }
            FwpmFreeMemory0((PVOID *)&Read);
        }
        Status = FwpmProviderContextDeleteById0(Engine, EmptyId);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }

    /* Deleting a live id succeeds, and the id is then unknown - to a read, and to a second delete,
     * which must not report success twice for the one context. */
    Status = FwpmProviderContextDeleteById0(Engine, Id);
    ok_eq_hex(Status, STATUS_SUCCESS);

    Read = NULL;
    Status = FwpmProviderContextGetById0(Engine, Id, &Read);
    ok_eq_hex(Status, STATUS_FWP_PROVIDER_CONTEXT_NOT_FOUND);

    Status = FwpmProviderContextDeleteById0(Engine, Id);
    ok_eq_hex(Status, STATUS_FWP_PROVIDER_CONTEXT_NOT_FOUND);
}

static
VOID
RunTests(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    FWPM_SESSION0 Session;
    HANDLE Engine = NULL;
    UINT64 Id = 0, EmptyId = 0;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DeviceObject);

    RtlZeroMemory(&Session, sizeof(Session));
    Session.flags = FWPM_SESSION_FLAG_DYNAMIC;
    Status = FwpmEngineOpen0(NULL, RPC_C_AUTHN_WINNT, NULL, &Session, &Engine);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        return;
    }

    /* Ordered so that every check able to report a wrong answer runs before the first read: the
     * read is a raising stub at the base of this series and takes the machine with it, so anything
     * below it would never run on the red leg and would prove nothing. */
    TestDeleteUnknownId(Engine);
    TestAddDuplicateKey(Engine, &Id);
    TestBadDataBuffer(Engine, &EmptyId);
    TestHugeBlob(Engine);
    TestReadBack(Engine, Id, EmptyId);

    /* a dynamic session: its objects go with it */
    Status = FwpmEngineClose0(Engine);
    ok_eq_hex(Status, STATUS_SUCCESS);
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

    *DeviceName = L"WfpPctx";
    KmtRegisterMessageHandler(0, NULL, TestMessageHandler);
    return STATUS_SUCCESS;
}

VOID
TestUnload(
    IN PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(DriverObject);
}

static
NTSTATUS
TestMessageHandler(
    IN PDEVICE_OBJECT DeviceObject,
    IN ULONG ControlCode,
    IN PVOID Buffer OPTIONAL,
    IN SIZE_T InLength,
    IN OUT PSIZE_T OutLength)
{
    UNREFERENCED_PARAMETER(Buffer);
    UNREFERENCED_PARAMETER(InLength);

    if (ControlCode != IOCTL_WFPPCTX_RUN)
    {
        return STATUS_NOT_SUPPORTED;
    }
    RunTests(DeviceObject);
    *OutLength = 0;
    return STATUS_SUCCESS;
}
