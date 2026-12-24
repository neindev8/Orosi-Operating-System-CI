/*
 * PROJECT:     shell32
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Programs and Features inside the calling Explorer window; the page is appwiz.cpl's
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include "precomp.h"

EXTERN_C const CLSID CLSID_ProgramsAndFeatures =
    { 0x7b81be6a, 0xce2b, 0x4676, { 0xa2, 0x9e, 0xeb, 0x90, 0x7a, 0x51, 0x26, 0xc5 } };

typedef HWND (WINAPI *PFN_CREATE_PROGRAMS_VIEW)(HWND hwndParent, const RECT *prc, IShellBrowser *psb);
typedef BOOL (WINAPI *PFN_PROGRAMS_VIEW_KEY)(HWND hwndView, MSG *pmsg);

class CProgramsView :
    public CComObjectRootEx<CComMultiThreadModelNoCS>,
    public IShellView
{
private:
    HWND m_hwnd;
    FOLDERSETTINGS m_fs;
    PFN_PROGRAMS_VIEW_KEY m_pfnKey;

public:
    CProgramsView() : m_hwnd(NULL), m_pfnKey(NULL)
    {
        ZeroMemory(&m_fs, sizeof(m_fs));
    }

    // IOleWindow
    STDMETHOD(GetWindow)(HWND *lphwnd) override
    {
        if (!lphwnd)
            return E_POINTER;
        *lphwnd = m_hwnd;
        return S_OK;
    }
    STDMETHOD(ContextSensitiveHelp)(BOOL) override { return E_NOTIMPL; }

    // IShellView
    STDMETHOD(TranslateAccelerator)(MSG *pmsg) override
    {
        if (m_hwnd && pmsg && (pmsg->hwnd == m_hwnd || ::IsChild(m_hwnd, pmsg->hwnd)) &&
            m_pfnKey(m_hwnd, pmsg))
        {
            return S_OK;
        }
        return S_FALSE;
    }
    STDMETHOD(EnableModeless)(BOOL) override { return S_OK; }
    STDMETHOD(UIActivate)(UINT uState) override
    {
        if (uState == SVUIA_ACTIVATE_FOCUS && m_hwnd)
            ::SetFocus(::GetNextDlgTabItem(m_hwnd, NULL, FALSE));
        return S_OK;
    }
    STDMETHOD(Refresh)() override
    {
        if (m_hwnd)
        {
            MSG msg = { m_hwnd, WM_KEYDOWN, VK_F5 };
            m_pfnKey(m_hwnd, &msg);
        }
        return S_OK;
    }
    STDMETHOD(CreateViewWindow)(IShellView *, LPCFOLDERSETTINGS lpfs, IShellBrowser *psb, RECT *prcView, HWND *phWnd) override
    {
        HWND hParent = NULL;
        RECT rc = { 0, 0, 0, 0 };

        if (m_hwnd)
            return E_UNEXPECTED;
        if (!lpfs || !psb || !phWnd)
            return E_INVALIDARG;
        *phWnd = NULL;
        if (FAILED_UNEXPECTEDLY(psb->GetWindow(&hParent)) || !hParent)
            return E_FAIL;
        if (prcView)
            rc = *prcView;
        m_fs = *lpfs;

        /* Stays loaded: the page's window class and loader thread live in it */
        static HMODULE s_hAppwiz = NULL;
        if (!s_hAppwiz)
        {
            WCHAR szPath[MAX_PATH];
            UINT cch = GetSystemDirectoryW(szPath, _countof(szPath));
            if (!cch || cch >= _countof(szPath) || !PathAppendW(szPath, L"appwiz.cpl"))
                return E_FAIL;
            s_hAppwiz = LoadLibraryW(szPath);
        }
        PFN_CREATE_PROGRAMS_VIEW pfnCreate = s_hAppwiz ?
            (PFN_CREATE_PROGRAMS_VIEW)GetProcAddress(s_hAppwiz, "ProgramsAndFeaturesCreateView") : NULL;
        m_pfnKey = s_hAppwiz ?
            (PFN_PROGRAMS_VIEW_KEY)GetProcAddress(s_hAppwiz, "ProgramsAndFeaturesTranslateKey") : NULL;
        if (!pfnCreate || !m_pfnKey)
            return E_FAIL;
        m_hwnd = pfnCreate(hParent, &rc, psb);
        if (!m_hwnd)
            return E_FAIL;
        *phWnd = m_hwnd;
        return S_OK;
    }
    STDMETHOD(DestroyViewWindow)() override
    {
        if (m_hwnd && ::IsWindow(m_hwnd))
            ::DestroyWindow(m_hwnd);
        m_hwnd = NULL;
        return S_OK;
    }
    STDMETHOD(GetCurrentInfo)(LPFOLDERSETTINGS lpfs) override
    {
        if (!lpfs)
            return E_POINTER;
        *lpfs = m_fs;
        return S_OK;
    }
    STDMETHOD(AddPropertySheetPages)(DWORD, LPFNSVADDPROPSHEETPAGE, LPARAM) override { return E_NOTIMPL; }
    STDMETHOD(SaveViewState)() override { return S_OK; }
    STDMETHOD(SelectItem)(PCUITEMID_CHILD, SVSIF) override { return E_NOTIMPL; }
    STDMETHOD(GetItemObject)(UINT, REFIID, LPVOID *ppv) override
    {
        if (ppv)
            *ppv = NULL;
        return E_NOINTERFACE;
    }

    DECLARE_NOT_AGGREGATABLE(CProgramsView)
    DECLARE_PROTECT_FINAL_CONSTRUCT()

    BEGIN_COM_MAP(CProgramsView)
    COM_INTERFACE_ENTRY_IID(IID_IOleWindow, IOleWindow)
    COM_INTERFACE_ENTRY_IID(IID_IShellView, IShellView)
    END_COM_MAP()
};

/* ---------------------------------------------------------------------------------------------- */

CProgramsFolder::CProgramsFolder() :
    m_pidlRoot(NULL)
{
}

CProgramsFolder::~CProgramsFolder()
{
    if (m_pidlRoot)
        ILFree(m_pidlRoot);
}

HRESULT WINAPI CProgramsFolder::GetClassID(CLSID *lpClassId)
{
    if (!lpClassId)
        return E_POINTER;
    *lpClassId = CLSID_ProgramsAndFeatures;
    return S_OK;
}

HRESULT WINAPI CProgramsFolder::Initialize(PCIDLIST_ABSOLUTE pidl)
{
    if (m_pidlRoot)
        ILFree(m_pidlRoot);
    m_pidlRoot = ILClone(pidl);
    return m_pidlRoot ? S_OK : E_OUTOFMEMORY;
}

HRESULT WINAPI CProgramsFolder::GetCurFolder(PIDLIST_ABSOLUTE *pidl)
{
    if (!pidl)
        return E_POINTER;
    *pidl = ILClone(m_pidlRoot);
    return *pidl ? S_OK : E_FAIL;
}

HRESULT WINAPI CProgramsFolder::ParseDisplayName(HWND hwndOwner, LPBC pbc, LPOLESTR lpszDisplayName,
    DWORD *pchEaten, PIDLIST_RELATIVE *ppidl, DWORD *pdwAttributes)
{
    if (ppidl)
        *ppidl = NULL;
    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}

HRESULT WINAPI CProgramsFolder::EnumObjects(HWND hwndOwner, DWORD dwFlags, LPENUMIDLIST *ppEnumIDList)
{
    /* the page lists the programs, the folder has no children */
    return ShellObjectCreator<CEnumIDListBase>(IID_PPV_ARG(IEnumIDList, ppEnumIDList));
}

HRESULT WINAPI CProgramsFolder::BindToObject(PCUIDLIST_RELATIVE pidl, LPBC pbcReserved, REFIID riid, LPVOID *ppvOut)
{
    if (ppvOut)
        *ppvOut = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI CProgramsFolder::BindToStorage(PCUIDLIST_RELATIVE pidl, LPBC pbcReserved, REFIID riid, LPVOID *ppvOut)
{
    if (ppvOut)
        *ppvOut = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI CProgramsFolder::CompareIDs(LPARAM lParam, PCUIDLIST_RELATIVE pidl1, PCUIDLIST_RELATIVE pidl2)
{
    return MAKE_COMPARE_HRESULT(0);
}

HRESULT WINAPI CProgramsFolder::CreateViewObject(HWND hwndOwner, REFIID riid, LPVOID *ppvOut)
{
    if (!ppvOut)
        return E_INVALIDARG;
    *ppvOut = NULL;
    /* a Control Panel page: no navigation pane by default, as in Windows */
    if (IsEqualIID(riid, IID_IExplorerPaneVisibility))
        return CPaneVisibility_CreateInstance(EPS_DEFAULT_OFF, riid, ppvOut);
    if (!IsEqualIID(riid, IID_IShellView))
        return E_NOINTERFACE;

    CComPtr<CProgramsView> pView;
    HRESULT hr = ShellObjectCreator(pView);
    if (FAILED_UNEXPECTEDLY(hr))
        return hr;
    return pView->QueryInterface(riid, ppvOut);
}

HRESULT WINAPI CProgramsFolder::GetAttributesOf(UINT cidl, PCUITEMID_CHILD_ARRAY apidl, DWORD *rgfInOut)
{
    if (!rgfInOut)
        return E_INVALIDARG;
    *rgfInOut &= SFGAO_FOLDER | SFGAO_BROWSABLE | SFGAO_CANLINK;
    return S_OK;
}

HRESULT WINAPI CProgramsFolder::GetUIObjectOf(HWND hwndOwner, UINT cidl, PCUITEMID_CHILD_ARRAY apidl,
    REFIID riid, UINT *prgfInOut, LPVOID *ppvOut)
{
    if (ppvOut)
        *ppvOut = NULL;
    return E_NOINTERFACE;
}

HRESULT WINAPI CProgramsFolder::GetDisplayNameOf(PCUITEMID_CHILD pidl, DWORD dwFlags, LPSTRRET strRet)
{
    return E_INVALIDARG;
}

HRESULT WINAPI CProgramsFolder::SetNameOf(HWND hwndOwner, PCUITEMID_CHILD pidl, LPCOLESTR lpName,
    DWORD dwFlags, PITEMID_CHILD *pPidlOut)
{
    return E_NOTIMPL;
}

HRESULT WINAPI CProgramsFolder::GetDefaultSearchGUID(GUID *pguid)
{
    return E_NOTIMPL;
}

HRESULT WINAPI CProgramsFolder::EnumSearches(IEnumExtraSearch **ppenum)
{
    return E_NOTIMPL;
}

HRESULT WINAPI CProgramsFolder::GetDefaultColumn(DWORD dwRes, ULONG *pSort, ULONG *pDisplay)
{
    return E_NOTIMPL;
}

HRESULT WINAPI CProgramsFolder::GetDefaultColumnState(UINT iColumn, DWORD *pcsFlags)
{
    return E_NOTIMPL;
}

HRESULT WINAPI CProgramsFolder::GetDetailsEx(PCUITEMID_CHILD pidl, const SHCOLUMNID *pscid, VARIANT *pv)
{
    return E_NOTIMPL;
}

HRESULT WINAPI CProgramsFolder::GetDetailsOf(PCUITEMID_CHILD pidl, UINT iColumn, SHELLDETAILS *psd)
{
    return E_NOTIMPL;
}

HRESULT WINAPI CProgramsFolder::MapColumnToSCID(UINT column, SHCOLUMNID *pscid)
{
    return E_NOTIMPL;
}
