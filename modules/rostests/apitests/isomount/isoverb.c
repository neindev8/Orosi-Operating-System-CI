/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests the mount verb of disc image files without showing UI
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>

static const GUID CLSID_Mount =
    { 0x9ab3b1c9, 0x3225, 0x4bb4, { 0x93, 0xb6, 0xbf, 0xb3, 0xc0, 0xd9, 0x37, 0x43 } };

static IShellItemArray *make_selection(const WCHAR *path)
{
    IShellItem *item = NULL;
    IShellItemArray *array = NULL;

    if (FAILED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item)))
        return NULL;
    if (FAILED(SHCreateShellItemArrayFromShellItem(item, &IID_IShellItemArray, (void **)&array)))
        array = NULL;
    item->lpVtbl->Release(item);
    return array;
}

static void test_title(void)
{
    IExplorerCommand *cmd = NULL;
    WCHAR *title = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_Mount, NULL, CLSCTX_INPROC_SERVER, &IID_IExplorerCommand, (void **)&cmd);

    ok(hr == S_OK, "CoCreateInstance: 0x%08lx\n", hr);
    if (hr != S_OK)
        return;
    hr = cmd->lpVtbl->GetTitle(cmd, NULL, &title);
    ok(hr == S_OK, "GetTitle: 0x%08lx\n", hr);
    if (hr == S_OK)
    {
        ok(title && title[0], "empty title\n");
        CoTaskMemFree(title);
    }
    cmd->lpVtbl->Release(cmd);
}

static void test_corrupt(void)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    BYTE *data;
    DWORD i, n;
    HANDLE file;
    IExecuteCommand *exec = NULL;
    IObjectWithSelection *sel = NULL;
    IShellItemArray *array;
    HRESULT hr;

    GetTempPathW(MAX_PATH, dir);
    wsprintfW(path, L"%sisoverb%lu.iso", dir, GetCurrentProcessId());
    data = HeapAlloc(GetProcessHeap(), 0, 1024 * 1024);
    for (i = 0; i < 1024 * 1024; i++)
        data[i] = (BYTE)(i * 131 + 7);
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    ok(file != INVALID_HANDLE_VALUE, "create: %lu\n", GetLastError());
    if (file != INVALID_HANDLE_VALUE)
    {
        WriteFile(file, data, 1024 * 1024, &n, NULL);
        CloseHandle(file);
    }
    HeapFree(GetProcessHeap(), 0, data);

    hr = CoCreateInstance(&CLSID_Mount, NULL, CLSCTX_INPROC_SERVER, &IID_IExecuteCommand, (void **)&exec);
    ok(hr == S_OK, "CoCreateInstance: 0x%08lx\n", hr);
    if (hr == S_OK)
    {
        array = make_selection(path);
        ok(array != NULL, "selection\n");
        hr = exec->lpVtbl->QueryInterface(exec, &IID_IObjectWithSelection, (void **)&sel);
        ok(hr == S_OK, "IObjectWithSelection: 0x%08lx\n", hr);
        if (hr == S_OK && array)
        {
            sel->lpVtbl->SetSelection(sel, array);
            exec->lpVtbl->SetNoShowUI(exec, TRUE);
            hr = exec->lpVtbl->Execute(exec);
            ok(hr == S_OK, "Execute on a corrupt image: 0x%08lx\n", hr);
        }
        if (sel)
            sel->lpVtbl->Release(sel);
        if (array)
            array->lpVtbl->Release(array);
        exec->lpVtbl->Release(exec);
    }
    DeleteFileW(path);
}

START_TEST(isoverb)
{
    CoInitialize(NULL);
    test_title();
    test_corrupt();
    CoUninitialize();
}
