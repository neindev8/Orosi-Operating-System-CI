/*
 * PROJECT:     Orosi API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for the Print Ticket API
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#define COBJMACROS

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winspool.h>
#include <objbase.h>
#include <prntvpt.h>

static BOOL stream_contains(IStream *stream, const char *text)
{
    HGLOBAL mem;
    char *data, *copy;
    SIZE_T size;
    BOOL found = FALSE;

    if (GetHGlobalFromStream(stream, &mem) != S_OK) return FALSE;
    size = GlobalSize(mem);
    copy = calloc(1, size + 1);
    data = GlobalLock(mem);
    if (copy && data)
    {
        memcpy(copy, data, size);
        found = strstr(copy, text) != NULL;
    }
    GlobalUnlock(mem);
    free(copy);
    return found;
}

static void rewind_stream(IStream *stream)
{
    LARGE_INTEGER zero = {{0}};
    IStream_Seek(stream, zero, STREAM_SEEK_SET, NULL);
}

static void test_without_provider(void)
{
    static const WCHAR missing[] = L"No such printer";
    HPTPROVIDER provider = NULL;
    DWORD version = 0, used;
    HRESULT hr;

    hr = PTQuerySchemaVersionSupport(NULL, &version);
    ok(FAILED(hr), "PTQuerySchemaVersionSupport returned %#lx\n", hr);
    hr = PTQuerySchemaVersionSupport(missing, &version);
    ok(FAILED(hr), "PTQuerySchemaVersionSupport returned %#lx\n", hr);
    hr = PTOpenProvider(missing, 1, &provider);
    ok(FAILED(hr), "PTOpenProvider returned %#lx\n", hr);
    hr = PTOpenProvider(missing, 2, &provider);
    ok(hr == E_INVALIDARG, "PTOpenProvider returned %#lx\n", hr);
    hr = PTOpenProviderEx(missing, 0, 1, &provider, &used);
    ok(hr == E_INVALIDARG, "PTOpenProviderEx returned %#lx\n", hr);
    hr = PTCloseProvider(NULL);
    ok(FAILED(hr), "PTCloseProvider returned %#lx\n", hr);
    hr = PTConvertDevModeToPrintTicket(NULL, 0, NULL, kPTJobScope, NULL);
    ok(FAILED(hr), "PTConvertDevModeToPrintTicket returned %#lx\n", hr);
    hr = PTConvertPrintTicketToDevMode(NULL, NULL, kUserDefaultDevmode, kPTJobScope, NULL, NULL, NULL);
    ok(FAILED(hr), "PTConvertPrintTicketToDevMode returned %#lx\n", hr);
    hr = PTMergeAndValidatePrintTicket(NULL, NULL, NULL, kPTJobScope, NULL, NULL);
    ok(FAILED(hr), "PTMergeAndValidatePrintTicket returned %#lx\n", hr);
    hr = PTGetPrintCapabilities(NULL, NULL, NULL, NULL);
    ok(FAILED(hr), "PTGetPrintCapabilities returned %#lx\n", hr);
    hr = PTGetPrintDeviceCapabilities(NULL, NULL, NULL, NULL);
    ok(FAILED(hr), "PTGetPrintDeviceCapabilities returned %#lx\n", hr);
    hr = PTGetPrintDeviceResources(NULL, NULL, NULL, NULL, NULL);
    ok(FAILED(hr), "PTGetPrintDeviceResources returned %#lx\n", hr);
    hr = PTReleaseMemory(NULL);
    ok(hr == S_OK, "PTReleaseMemory returned %#lx\n", hr);
}

static void test_with_printer(WCHAR *name)
{
    IStream *ticket = NULL, *merged = NULL, *caps = NULL;
    HPTPROVIDER provider = NULL;
    DEVMODEW dm = {{0}}, *out = NULL;
    DWORD version = 0;
    ULONG size = 0;
    HRESULT hr;

    hr = PTQuerySchemaVersionSupport(name, &version);
    ok(hr == S_OK && version == 1, "PTQuerySchemaVersionSupport returned %#lx, %lu\n", hr, version);

    hr = PTOpenProvider(name, 1, &provider);
    ok(hr == S_OK, "PTOpenProvider returned %#lx\n", hr);
    if (hr != S_OK) return;

    dm.dmSize = sizeof(dm);
    dm.dmSpecVersion = DM_SPECVERSION;
    dm.dmFields = DM_ORIENTATION | DM_PAPERSIZE | DM_COPIES;
    dm.dmOrientation = DMORIENT_LANDSCAPE;
    dm.dmPaperSize = DMPAPER_A4;
    dm.dmCopies = 3;

    CreateStreamOnHGlobal(NULL, TRUE, &ticket);
    CreateStreamOnHGlobal(NULL, TRUE, &merged);
    CreateStreamOnHGlobal(NULL, TRUE, &caps);

    hr = PTConvertDevModeToPrintTicket(provider, sizeof(dm), &dm, kPTJobScope, ticket);
    ok(hr == S_OK, "PTConvertDevModeToPrintTicket returned %#lx\n", hr);
    ok(stream_contains(ticket, "psk:Landscape"), "no orientation in ticket\n");

    rewind_stream(ticket);
    hr = PTConvertPrintTicketToDevMode(provider, ticket, kUserDefaultDevmode, kPTJobScope,
                                       &size, &out, NULL);
    ok(hr == S_OK, "PTConvertPrintTicketToDevMode returned %#lx\n", hr);
    if (hr == S_OK)
    {
        ok(out->dmOrientation == DMORIENT_LANDSCAPE, "orientation %d\n", out->dmOrientation);
        ok(out->dmPaperSize == DMPAPER_A4, "paper %d\n", out->dmPaperSize);
        ok(out->dmCopies == 3, "copies %d\n", out->dmCopies);
        ok(out->dmSpecVersion == DM_SPECVERSION, "spec version %#x\n", out->dmSpecVersion);
        PTReleaseMemory(out);
    }

    rewind_stream(ticket);
    hr = PTMergeAndValidatePrintTicket(provider, ticket, NULL, kPTJobScope, merged, NULL);
    ok(SUCCEEDED(hr), "PTMergeAndValidatePrintTicket returned %#lx\n", hr);

    hr = PTGetPrintCapabilities(provider, NULL, caps, NULL);
    ok(hr == S_OK, "PTGetPrintCapabilities returned %#lx\n", hr);
    ok(stream_contains(caps, "PrintCapabilities"), "no capabilities document\n");

    IStream_Release(ticket);
    IStream_Release(merged);
    IStream_Release(caps);
    hr = PTCloseProvider(provider);
    ok(hr == S_OK, "PTCloseProvider returned %#lx\n", hr);
}

START_TEST(prntvpt)
{
    PRINTER_INFO_4W *info = NULL;
    DWORD size = 0, count = 0;

    CoInitialize(NULL);
    test_without_provider();

    EnumPrintersW(PRINTER_ENUM_LOCAL, NULL, 4, NULL, 0, &size, &count);
    if (size)
        info = malloc(size);
    if (info && EnumPrintersW(PRINTER_ENUM_LOCAL, NULL, 4, (BYTE *)info, size, &size, &count) && count)
        test_with_printer(info[0].pPrinterName);
    else
        skip("no printer installed\n");

    free(info);
    CoUninitialize();
}
