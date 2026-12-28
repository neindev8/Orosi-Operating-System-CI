/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     A WM_DROPFILES target gets its own HDROP, not the one of the data object
 */

#include <apitest.h>
#include <shlobj.h>

static const WCHAR g_ClassName[] = L"DropFilesTestWindow";
static HGLOBAL g_SourceHdrop;
static ULONG g_Drops;
static UINT g_DroppedFiles;
static BOOL g_SamePointer;
static LONG g_Refs = 1;

static HRESULT WINAPI Data_QueryInterface(IDataObject *This, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDataObject))
    {
        *ppv = This;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI Data_AddRef(IDataObject *This) { return InterlockedIncrement(&g_Refs); }
static ULONG WINAPI Data_Release(IDataObject *This) { return InterlockedDecrement(&g_Refs); }

static HRESULT WINAPI Data_GetData(IDataObject *This, FORMATETC *fmt, STGMEDIUM *med)
{
    static const WCHAR files[] = L"C:\\dropfiles-a.txt\0C:\\dropfiles-b.txt\0";
    DROPFILES *df;

    if (fmt->cfFormat != CF_HDROP || !(fmt->tymed & TYMED_HGLOBAL))
        return DV_E_FORMATETC;

    /* Like the shell, a new block per request that the caller owns and releases */
    g_SourceHdrop = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(*df) + sizeof(files) + sizeof(WCHAR));
    if (!g_SourceHdrop)
        return E_OUTOFMEMORY;
    df = GlobalLock(g_SourceHdrop);
    df->pFiles = sizeof(*df);
    df->fWide = TRUE;
    memcpy(df + 1, files, sizeof(files));
    GlobalUnlock(g_SourceHdrop);

    med->tymed = TYMED_HGLOBAL;
    med->hGlobal = g_SourceHdrop;
    med->pUnkForRelease = NULL;
    return S_OK;
}

static HRESULT WINAPI Data_GetDataHere(IDataObject *This, FORMATETC *fmt, STGMEDIUM *med) { return E_NOTIMPL; }

static HRESULT WINAPI Data_QueryGetData(IDataObject *This, FORMATETC *fmt)
{
    return fmt->cfFormat == CF_HDROP && (fmt->tymed & TYMED_HGLOBAL) ? S_OK : DV_E_FORMATETC;
}

static HRESULT WINAPI Data_GetCanonicalFormatEtc(IDataObject *This, FORMATETC *in, FORMATETC *out) { return E_NOTIMPL; }
static HRESULT WINAPI Data_SetData(IDataObject *This, FORMATETC *fmt, STGMEDIUM *med, BOOL release) { return E_NOTIMPL; }
static HRESULT WINAPI Data_EnumFormatEtc(IDataObject *This, DWORD dir, IEnumFORMATETC **e) { return E_NOTIMPL; }
static HRESULT WINAPI Data_DAdvise(IDataObject *This, FORMATETC *f, DWORD a, IAdviseSink *s, DWORD *c) { return OLE_E_ADVISENOTSUPPORTED; }
static HRESULT WINAPI Data_DUnadvise(IDataObject *This, DWORD c) { return OLE_E_ADVISENOTSUPPORTED; }
static HRESULT WINAPI Data_EnumDAdvise(IDataObject *This, IEnumSTATDATA **e) { return OLE_E_ADVISENOTSUPPORTED; }

static IDataObjectVtbl g_DataVtbl =
{
    Data_QueryInterface, Data_AddRef, Data_Release, Data_GetData, Data_GetDataHere, Data_QueryGetData,
    Data_GetCanonicalFormatEtc, Data_SetData, Data_EnumFormatEtc, Data_DAdvise, Data_DUnadvise, Data_EnumDAdvise
};
static IDataObject g_DataObject = { &g_DataVtbl };

static HRESULT WINAPI Src_QueryInterface(IDropSource *This, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDropSource))
    {
        *ppv = This;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI Src_AddRef(IDropSource *This) { return 2; }
static ULONG WINAPI Src_Release(IDropSource *This) { return 1; }

static HRESULT WINAPI Src_QueryContinueDrag(IDropSource *This, BOOL escape, DWORD keys)
{
    if (escape)
        return DRAGDROP_S_CANCEL;
    return (keys & MK_LBUTTON) ? S_OK : DRAGDROP_S_DROP;
}

static HRESULT WINAPI Src_GiveFeedback(IDropSource *This, DWORD effect) { return DRAGDROP_S_USEDEFAULTCURSORS; }

static IDropSourceVtbl g_SourceVtbl = { Src_QueryInterface, Src_AddRef, Src_Release, Src_QueryContinueDrag, Src_GiveFeedback };
static IDropSource g_DropSource = { &g_SourceVtbl };

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_DROPFILES)
    {
        HDROP drop = (HDROP)wp;

        g_Drops++;
        g_SamePointer = (HGLOBAL)drop == g_SourceHdrop;
        g_DroppedFiles = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
        DragFinish(drop);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI MouseThread(void *param)
{
    POINT *target = param;

    Sleep(300);
    mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
    Sleep(200);
    SetCursorPos(target->x - 20, target->y - 20);
    Sleep(200);
    SetCursorPos(target->x, target->y);
    Sleep(300);
    mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
    return 0;
}

START_TEST(dropfiles)
{
    WNDCLASSW wc = { 0 };
    HWND hwnd;
    HRESULT hr;
    HANDLE thread;
    POINT pt;
    DWORD effect = DROPEFFECT_COPY;
    MSG msg;
    DWORD end;

    hr = OleInitialize(NULL);
    ok(hr == S_OK, "OleInitialize returned 0x%08lx\n", hr);

    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = g_ClassName;
    RegisterClassW(&wc);
    hwnd = CreateWindowExW(WS_EX_ACCEPTFILES | WS_EX_TOPMOST, g_ClassName, L"drop here", WS_POPUP | WS_VISIBLE,
                           100, 100, 200, 200, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd)
    {
        skip("Cannot create the target window\n");
        OleUninitialize();
        return;
    }
    UpdateWindow(hwnd);

    pt.x = 200;
    pt.y = 200;
    SetCursorPos(100, 100);
    thread = CreateThread(NULL, 0, MouseThread, &pt, 0, NULL);
    hr = DoDragDrop(&g_DataObject, &g_DropSource, DROPEFFECT_COPY, &effect);
    WaitForSingleObject(thread, 5000);
    CloseHandle(thread);

    end = GetTickCount() + 2000;
    while (!g_Drops && GetTickCount() < end)
    {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
        Sleep(10);
    }

    if (!g_Drops)
    {
        skip("No drop was delivered (no input desktop?), hr 0x%08lx\n", hr);
    }
    else
    {
        ok(g_Drops == 1, "%lu WM_DROPFILES messages\n", g_Drops);
        ok(!g_SamePointer, "The target received the HGLOBAL of the data object\n");
        ok(g_DroppedFiles == 2, "%u files in the dropped HDROP\n", g_DroppedFiles);
        /* A double free of the HDROP corrupts the heap and fails here or earlier */
        ok(HeapValidate(GetProcessHeap(), 0, NULL), "The process heap is corrupt\n");
    }

    DestroyWindow(hwnd);
    UnregisterClassW(g_ClassName, wc.hInstance);
    OleUninitialize();
}
