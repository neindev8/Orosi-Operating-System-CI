/*
 * PROJECT:     LiberNT API Tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     General provider context ownership and transaction rollback
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <apitest.h>
#include <rpc.h>
#include <objbase.h>
#include <fwpmu.h>

static void
TestProviderData(HANDLE Engine)
{
    FWPM_PROVIDER0 Input = {0}, *Output = NULL;
    BYTE Data[] = {0x45, 0, 0x12};
    DWORD Error;

    if (FAILED(CoCreateGuid(&Input.providerKey)))
    {
        skip("Could not allocate provider key\n");
        return;
    }
    Input.displayData.name = L"Orosi provider test";
    Input.displayData.description = L"Binary data";
    Input.providerData.size = sizeof(Data);
    Input.providerData.data = Data;
    Error = FwpmProviderAdd0(Engine, &Input, NULL);
    ok(!Error, "Provider add returned %#lx\n", Error);
    if (Error)
        return;
    Error = FwpmProviderGetByKey0(Engine, &Input.providerKey, &Output);
    ok(!Error && Output, "Provider read returned %#lx\n", Error);
    if (Output)
    {
        ok(Output->displayData.name && !wcscmp(Output->displayData.name, Input.displayData.name),
           "Provider name mismatch\n");
        ok(Output->displayData.description && !wcscmp(Output->displayData.description, Input.displayData.description),
           "Provider description mismatch\n");
        ok(Output->providerData.size == sizeof(Data) && Output->providerData.data &&
           !memcmp(Output->providerData.data, Data, sizeof(Data)), "Provider data mismatch\n");
        FwpmFreeMemory0((void **)&Output);
    }
    Error = FwpmProviderDeleteByKey0(Engine, &Input.providerKey);
    ok(!Error, "Provider delete returned %#lx\n", Error);
}

START_TEST(contexts)
{
    BYTE Bytes[] = {0x41, 0x00, 0xfe, 0x22, 0xa3};
    FWP_BYTE_BLOB Blob = {sizeof(Bytes), Bytes};
    FWPM_PROVIDER_CONTEXT0 Input = {0}, *Output = NULL;
    FWPM_SESSION0 Session = {0};
    HANDLE Engine = NULL;
    DWORD Error;
    UINT64 Id = 123;

    Session.flags = FWPM_SESSION_FLAG_DYNAMIC;
    Error = FwpmEngineOpen0(NULL, RPC_C_AUTHN_WINNT, NULL, &Session, &Engine);
    if (Error == ERROR_ACCESS_DENIED)
    {
        skip("WFP management requires administrative access\n");
        return;
    }
    ok(!Error, "Engine open returned %lu\n", Error);
    if (Error)
        return;
    TestProviderData(Engine);
    if (FAILED(CoCreateGuid(&Input.providerContextKey)))
    {
        skip("Could not allocate a test key\n");
        goto Exit;
    }
    Input.type = FWPM_GENERAL_CONTEXT;
    Input.displayData.name = L"Orosi context test";
    Input.providerData = Blob;
    Error = FwpmProviderContextAdd0(Engine, &Input, NULL, &Id);
    ok(Error == (DWORD)FWP_E_NULL_POINTER && Id == 123, "Missing data returned %#lx\n", Error);
    Input.dataBuffer = &Blob;
    Error = FwpmProviderContextAdd0(Engine, &Input, NULL, &Id);
    ok(!Error, "Add returned %#lx\n", Error);
    if (Error)
        goto Exit;
    Error = FwpmProviderContextGetById0(Engine, Id, &Output);
    ok(!Error && Output, "Read returned %#lx\n", Error);
    if (Output)
    {
        ok(Output->providerContextId == Id && Output->type == FWPM_GENERAL_CONTEXT,
           "Wrong context identity\n");
        ok(Output->displayData.name && !wcscmp(Output->displayData.name, Input.displayData.name),
           "Wrong context name\n");
        ok(Output->providerData.size == sizeof(Bytes) && Output->providerData.data &&
           !memcmp(Output->providerData.data, Bytes, sizeof(Bytes)), "Wrong provider data\n");
        ok(Output->dataBuffer && Output->dataBuffer->size == sizeof(Bytes) &&
           Output->dataBuffer->data && !memcmp(Output->dataBuffer->data, Bytes, sizeof(Bytes)),
           "Wrong context data\n");
        FwpmFreeMemory0((void **)&Output);
    }
    Error = FwpmProviderContextDeleteById0(Engine, Id);
    ok(!Error, "Delete returned %#lx\n", Error);
    if (Error)
        goto Exit;
    Error = FwpmTransactionBegin0(Engine, 0);
    ok(!Error, "Begin returned %#lx\n", Error);
    if (Error)
        goto Exit;
    Error = FwpmProviderContextAdd0(Engine, &Input, NULL, &Id);
    ok(!Error, "Transactional add returned %#lx\n", Error);
    Error = FwpmTransactionAbort0(Engine);
    ok(!Error, "Abort returned %#lx\n", Error);
    Error = FwpmProviderContextGetById0(Engine, Id, &Output);
    ok(Error == (DWORD)FWP_E_PROVIDER_CONTEXT_NOT_FOUND && !Output,
       "Rolled back context returned %#lx\n", Error);
    if (Output)
        FwpmFreeMemory0((void **)&Output);
Exit:
    FwpmEngineClose0(Engine);
}
