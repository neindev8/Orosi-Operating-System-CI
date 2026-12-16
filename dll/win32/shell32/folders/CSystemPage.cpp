/*
 * PROJECT:     shell32
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Control Panel > System and Security > System: the "View basic information
 *              about your computer" page, drawn in the Explorer view pane
 *
 * The address bar, Back/Forward and Up belong to Explorer (the page is a PIDL of
 * CPersonalizationFolder, like Personalization). This view draws the left task pane and the
 * four sections. Colours come from the system palette, so the page follows light and dark.
 */

#include <precomp.h>
#include <reactos/buildno.h>
#include "CPersonalizationFolder.h"
#include "shelldpi.h"

#define SYS_MAX_HITS 12
#define SYS_CPL_ROOT L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\::{21EC2020-3AEA-1069-A2DD-08002B30309D}"

/* sysdm.cpl page numbers (Windows): 0 General, 1 Computer Name, 2 Hardware, 3 Advanced, 4 System Protection,
 * 5 Remote. sysdm maps each number to the page that really loaded. */
enum SYSACT
{
    SYSACT_HOME,
    SYSACT_DEVMGR,
    SYSACT_REMOTE,
    SYSACT_PROTECTION,
    SYSACT_ADVANCED,
    SYSACT_CHANGE,
    SYSACT_LICENSE,
    SYSACT_SECURITY
};

struct SYSHIT
{
    RECT rc;
    SYSACT act;
    BOOL enabled;
};

static BOOL SysIsSpanish(VOID)
{
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_SPANISH;
}

static PCWSTR SysText(PCWSTR en, PCWSTR es)
{
    return SysIsSpanish() ? es : en;
}

static VOID SysReadReg(HKEY root, PCWSTR key, PCWSTR value, PWSTR out, DWORD cch)
{
    DWORD cb = cch * sizeof(WCHAR);
    out[0] = UNICODE_NULL;
    if (RegGetValueW(root, key, value, RRF_RT_REG_SZ, NULL, out, &cb) != ERROR_SUCCESS)
        out[0] = UNICODE_NULL;
}

static VOID SysTrim(PWSTR s)
{
    PWSTR p = s;
    while (*p == L' ')
        p++;
    if (p != s)
        MoveMemory(s, p, (lstrlenW(p) + 1) * sizeof(WCHAR));
    int n = lstrlenW(s);
    while (n > 0 && s[n - 1] == L' ')
        s[--n] = UNICODE_NULL;
}

class CSystemView :
    public CComObjectRootEx<CComMultiThreadModelNoCS>,
    public CWindowImpl<CSystemView, CWindow, CControlWinTraits>,
    public IShellView
{
private:
    LPITEMIDLIST m_pidlRoot;
    CComPtr<IShellBrowser> m_psb;
    FOLDERSETTINGS m_fs;
    HFONT m_fontText, m_fontLink, m_fontTitle, m_fontSection;
    HBITMAP m_hWordmark;
    HICON m_hShield;
    int m_dpi;
    int m_hot;
    int m_focus;    /* index of the link that has the keyboard focus, -1 none */
    SYSHIT m_hits[SYS_MAX_HITS];
    int m_hitCount;

    WCHAR m_edition[128], m_version[128], m_cpu[160], m_mem[64], m_systype[96], m_touch[128];
    WCHAR m_compName[MAX_COMPUTERNAME_LENGTH + 2], m_fullName[256], m_desc[256], m_group[256];
    BOOL m_isDomain;

    int S(int v) { return MulDiv(v, m_dpi, 96); }

    VOID Gather()
    {
        static const WCHAR nt[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
        WCHAR tmp[160];
        DWORD cch;

        SysReadReg(HKEY_LOCAL_MACHINE, nt, L"ProductName", m_edition, _countof(m_edition));
        if (!m_edition[0])
            StringCchCopyW(m_edition, _countof(m_edition), L"Orosi");
        /* Orosi 5.0.<cut number>, see the version scheme */
        StringCchPrintfW(m_version, _countof(m_version), L"%s 5.0.%s", SysText(L"Version", L"Versi\x00F3n"), LIBERNT_LBI_BUILD_WSTR);

        SysReadReg(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString",
                   tmp, _countof(tmp));
        SysTrim(tmp);
        DWORD mhz = 0, cb = sizeof(mhz);
        RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz", RRF_RT_REG_DWORD,
                     NULL, &mhz, &cb);
        if (mhz)
            StringCchPrintfW(m_cpu, _countof(m_cpu), L"%s   %u.%02u GHz", tmp, mhz / 1000, (mhz % 1000) / 10);
        else
            StringCchCopyW(m_cpu, _countof(m_cpu), tmp);

        MEMORYSTATUSEX ms = { sizeof(ms) };
        if (GlobalMemoryStatusEx(&ms))
        {
            ULONGLONG tenth = (ms.ullTotalPhys * 10 + (1ULL << 29)) >> 30; /* GB in tenths, rounded */
            StringCchPrintfW(m_mem, _countof(m_mem), L"%u.%u GB", (UINT)(tenth / 10), (UINT)(tenth % 10));
        }

        SYSTEM_INFO si;
        GetNativeSystemInfo(&si);
        if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64)
            StringCchCopyW(m_systype, _countof(m_systype), SysText(L"64-bit Operating System, x64-based processor",
                           L"Sistema operativo de 64 bits, procesador basado en x64"));
        else
            StringCchCopyW(m_systype, _countof(m_systype), SysText(L"32-bit Operating System, x86-based processor",
                           L"Sistema operativo de 32 bits, procesador basado en x86"));

        int dig = GetSystemMetrics(94 /* SM_DIGITIZER */);
        if (dig & 0xC0 /* NID_INTEGRATED_TOUCH | NID_EXTERNAL_TOUCH */)
            StringCchCopyW(m_touch, _countof(m_touch), SysText(L"Touch Input is available for this Display",
                           L"La entrada t\x00E1" L"ctil est\x00E1 disponible para esta pantalla"));
        else
            StringCchCopyW(m_touch, _countof(m_touch), SysText(L"No Pen or Touch Input is available for this Display",
                           L"No hay entrada de l\x00E1piz ni t\x00E1" L"ctil disponible para esta pantalla"));

        cch = _countof(m_compName);
        if (!GetComputerNameExW(ComputerNameDnsHostname, m_compName, &cch))
            m_compName[0] = UNICODE_NULL;
        cch = _countof(m_fullName);
        if (!GetComputerNameExW(ComputerNameDnsFullyQualified, m_fullName, &cch))
            StringCchCopyW(m_fullName, _countof(m_fullName), m_compName);
        SysReadReg(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\LanmanServer\\Parameters", L"srvcomment",
                   m_desc, _countof(m_desc));

        /* Workgroup or domain: NetGetJoinInformation when netapi32 is there, WORKGROUP otherwise */
        StringCchCopyW(m_group, _countof(m_group), L"WORKGROUP");
        m_isDomain = FALSE;
        HMODULE hNet = LoadLibraryW(L"netapi32.dll");
        if (hNet)
        {
            typedef DWORD (WINAPI *PFN_JOIN)(LPCWSTR, LPWSTR *, PDWORD);
            typedef DWORD (WINAPI *PFN_FREE)(LPVOID);
            PFN_JOIN pJoin = (PFN_JOIN)GetProcAddress(hNet, "NetGetJoinInformation");
            PFN_FREE pFree = (PFN_FREE)GetProcAddress(hNet, "NetApiBufferFree");
            LPWSTR name = NULL;
            DWORD type = 0;
            if (pJoin && pFree && pJoin(NULL, &name, &type) == 0 && name)
            {
                if (type == 1 /* NetSetupWorkgroupName */ || type == 3 /* NetSetupDomainName */)
                {
                    StringCchCopyW(m_group, _countof(m_group), name);
                    m_isDomain = (type == 3);
                }
                pFree(name);
            }
            FreeLibrary(hNet);
        }
    }

    VOID LoadArt()
    {
        m_dpi = (int)SHELL_GetDpi(NULL);
        UINT id = SHELL_WordmarkIdForDpi(m_dpi);
        m_hWordmark = (HBITMAP)LoadImageW(shell32_hInstance, MAKEINTRESOURCEW(id), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);

        SHSTOCKICONINFO sii = { sizeof(sii) };
        if (SUCCEEDED(SHGetStockIconInfo(SIID_SHIELD, SHGSI_ICON | SHGSI_SMALLICON, &sii)))
            m_hShield = sii.hIcon;
    }

    VOID CreateFonts()
    {
        LOGFONTW lf;
        GetObjectW(GetStockObject(DEFAULT_GUI_FONT), sizeof(lf), &lf);
        lf.lfWeight = FW_NORMAL;
        m_fontText = CreateFontIndirectW(&lf);
        lf.lfUnderline = TRUE;
        m_fontLink = CreateFontIndirectW(&lf);
        lf.lfUnderline = FALSE;
        m_fontSection = CreateFontIndirectW(&lf);
        lf.lfHeight = lf.lfHeight * 3 / 2;
        m_fontTitle = CreateFontIndirectW(&lf);
    }

    VOID DeleteArt()
    {
        if (m_fontText) DeleteObject(m_fontText);
        if (m_fontLink) DeleteObject(m_fontLink);
        if (m_fontTitle) DeleteObject(m_fontTitle);
        if (m_fontSection) DeleteObject(m_fontSection);
        if (m_hWordmark) DeleteObject(m_hWordmark);
        if (m_hShield) DestroyIcon(m_hShield);
        m_fontText = m_fontLink = m_fontTitle = m_fontSection = NULL;
        m_hWordmark = NULL;
        m_hShield = NULL;
    }

    int TextW(HDC hdc, PCWSTR t)
    {
        SIZE sz;
        GetTextExtentPoint32W(hdc, t, lstrlenW(t), &sz);
        return sz.cx;
    }

    VOID Text(HDC hdc, PCWSTR t, int x, int y, COLORREF c)
    {
        SetTextColor(hdc, c);
        TextOutW(hdc, x, y, t, lstrlenW(t));
    }

    /* A link at (x, y); returns the width. withShield draws the shield icon first. */
    int Link(HDC hdc, PCWSTR t, int x, int y, SYSACT act, BOOL enabled, BOOL withShield)
    {
        int w = 0, ico = S(16), gap = S(6);
        if (withShield && m_hShield)
        {
            DrawIconEx(hdc, x, y, m_hShield, ico, ico, 0, NULL, DI_NORMAL);
            w = ico + gap;
        }
        SelectObject(hdc, enabled ? m_fontLink : m_fontText);
        int tw = TextW(hdc, t);
        COLORREF c = !enabled ? GetSysColor(COLOR_GRAYTEXT)
                              : (m_hitCount == m_hot ? GetSysColor(COLOR_HIGHLIGHT) : GetSysColor(COLOR_HOTLIGHT));
        Text(hdc, t, x + w, y, c);
        if (m_hitCount == m_focus && GetFocus() == m_hWnd)
        {
            RECT rf = { x - 2, y - 2, x + w + tw + 2, y + ico + 2 };
            SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
            DrawFocusRect(hdc, &rf);
        }
        if (m_hitCount < SYS_MAX_HITS)
        {
            SYSHIT &h = m_hits[m_hitCount++];
            SetRect(&h.rc, x, y - 1, x + w + tw, y + ico + 1);
            h.act = act;
            h.enabled = enabled;
        }
        return w + tw;
    }

    VOID Section(HDC hdc, PCWSTR title, int x, int &y, int right)
    {
        SelectObject(hdc, m_fontSection);
        int tw = TextW(hdc, title);
        Text(hdc, title, x, y, GetSysColor(COLOR_WINDOWTEXT));
        int ry = y + S(9);
        HPEN pen = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_BTNSHADOW));
        HGDIOBJ old = SelectObject(hdc, pen);
        MoveToEx(hdc, x + tw + S(6), ry, NULL);
        LineTo(hdc, right, ry);
        SelectObject(hdc, old);
        DeleteObject(pen);
        y += S(30);
    }

    VOID Row(HDC hdc, PCWSTR label, PCWSTR value, int x, int xv, int &y)
    {
        SelectObject(hdc, m_fontText);
        Text(hdc, label, x, y, GetSysColor(COLOR_WINDOWTEXT));
        Text(hdc, value, xv, y, GetSysColor(COLOR_WINDOWTEXT));
        y += S(22);
    }

    VOID Draw(HDC hdc, const RECT *prc)
    {
        const int pane = S(190);
        const int x0 = pane + S(32);
        const int xv = x0 + S(170);
        const int right = prc->right - S(28);
        int y = S(24);

        FillRect(hdc, prc, (HBRUSH)(UINT_PTR)(COLOR_WINDOW + 1));
        SetBkMode(hdc, TRANSPARENT);
        m_hitCount = 0;

        /* left task pane */
        int ly = S(20);
        SelectObject(hdc, m_fontText);
        Link(hdc, SysText(L"Control Panel Home", L"Inicio del Panel de control"), S(14), ly, SYSACT_HOME, TRUE, FALSE);
        ly += S(36);
        Link(hdc, SysText(L"Device Manager", L"Administrador de dispositivos"), S(8), ly, SYSACT_DEVMGR, TRUE, TRUE);
        ly += S(24);
        Link(hdc, SysText(L"Remote settings", L"Configuraci\x00F3n de Acceso remoto"), S(8), ly, SYSACT_REMOTE, TRUE, TRUE);
        ly += S(24);
        Link(hdc, SysText(L"System protection", L"Protecci\x00F3n del sistema"), S(8), ly, SYSACT_PROTECTION, TRUE, TRUE);
        ly += S(24);
        Link(hdc, SysText(L"Advanced system settings", L"Configuraci\x00F3n avanzada del sistema"), S(8), ly,
             SYSACT_ADVANCED, TRUE, TRUE);
        int seeY = prc->bottom - S(64);
        SelectObject(hdc, m_fontText);
        Text(hdc, SysText(L"See also", L"Vea tambi\x00E9n"), S(14), seeY, GetSysColor(COLOR_WINDOWTEXT));
        Link(hdc, SysText(L"Security and Maintenance", L"Seguridad y mantenimiento"), S(14), seeY + S(24),
             SYSACT_SECURITY, TRUE, FALSE);

        /* title */
        SelectObject(hdc, m_fontTitle);
        Text(hdc, SysText(L"View basic information about your computer", L"Ver informaci\x00F3n b\x00E1sica del equipo"),
             x0, y, GetSysColor(COLOR_HOTLIGHT));
        y += S(46);

        /* edition + wordmark */
        Section(hdc, SysText(L"Orosi edition", L"Edici\x00F3n de Orosi"), x0, y, right);
        int yEdition = y;
        Row(hdc, m_edition, L"", x0 + S(20), x0 + S(20), y);
        Row(hdc, m_version, L"", x0 + S(20), x0 + S(20), y);
        Row(hdc, SysText(L"\x00A9 2026 Leeway Open Software. All rights reserved.",
                         L"\x00A9 2026 Leeway Open Software. Todos los derechos reservados."),
            L"", x0 + S(20), x0 + S(20), y);
        if (m_hWordmark)
        {
            BITMAP bm;
            GetObjectW(m_hWordmark, sizeof(bm), &bm);
            HDC mem = CreateCompatibleDC(hdc);
            HGDIOBJ oldBmp = SelectObject(mem, m_hWordmark);
            int wx = right - bm.bmWidth, wy = yEdition - S(6);
            if (wx < x0 + S(260))
                wx = x0 + S(260);
            if (bm.bmBitsPixel == 32)
            {
                BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                GdiAlphaBlend(hdc, wx, wy, bm.bmWidth, bm.bmHeight, mem, 0, 0, bm.bmWidth, bm.bmHeight, bf);
            }
            else
                BitBlt(hdc, wx, wy, bm.bmWidth, bm.bmHeight, mem, 0, 0, SRCCOPY);
            SelectObject(mem, oldBmp);
            DeleteDC(mem);
            if (wy + bm.bmHeight > y)
                y = wy + bm.bmHeight;
        }
        y += S(12);

        /* system */
        Section(hdc, SysText(L"System", L"Sistema"), x0, y, right);
        Row(hdc, SysText(L"Processor:", L"Procesador:"), m_cpu, x0 + S(20), xv, y);
        Row(hdc, SysText(L"Installed memory (RAM):", L"Memoria instalada (RAM):"), m_mem, x0 + S(20), xv, y);
        Row(hdc, SysText(L"System type:", L"Tipo de sistema:"), m_systype, x0 + S(20), xv, y);
        Row(hdc, SysText(L"Pen and Touch:", L"L\x00E1piz y t\x00E1" L"ctil:"), m_touch, x0 + S(20), xv, y);
        y += S(12);

        /* computer name */
        Section(hdc, SysText(L"Computer name, domain and workgroup settings",
                             L"Configuraci\x00F3n de nombre, dominio y grupo de trabajo del equipo"), x0, y, right);
        int yName = y;
        Row(hdc, SysText(L"Computer name:", L"Nombre de equipo:"), m_compName, x0 + S(20), xv, y);
        Row(hdc, SysText(L"Full computer name:", L"Nombre completo de equipo:"), m_fullName, x0 + S(20), xv, y);
        Row(hdc, SysText(L"Computer description:", L"Descripci\x00F3n del equipo:"), m_desc, x0 + S(20), xv, y);
        Row(hdc, m_isDomain ? SysText(L"Domain:", L"Dominio:") : SysText(L"Workgroup:", L"Grupo de trabajo:"),
            m_group, x0 + S(20), xv, y);
        {
            PCWSTR t = SysText(L"Change settings", L"Cambiar configuraci\x00F3n");
            SelectObject(hdc, m_fontLink);
            int w = TextW(hdc, t) + S(22);
            Link(hdc, t, right - w, yName, SYSACT_CHANGE, TRUE, TRUE);
        }
        y += S(12);

        /* activation: Orosi has none, only the license terms */
        Section(hdc, SysText(L"Orosi activation", L"Activaci\x00F3n de Orosi"), x0, y, right);
        Link(hdc, SysText(L"Read the Orosi license terms", L"Lea los t\x00E9rminos de licencia de Orosi"),
             x0 + S(20), y, SYSACT_LICENSE, TRUE, FALSE);
    }

    int HitTest(POINT pt)
    {
        for (int i = 0; i < m_hitCount; i++)
            if (PtInRect(&m_hits[i].rc, pt))
                return i;
        return -1;
    }

    VOID Activate(SYSACT act)
    {
        switch (act)
        {
            case SYSACT_HOME:
            {
                PIDLIST_ABSOLUTE pidl = NULL;
                if (m_psb && SUCCEEDED(SHParseDisplayName(SYS_CPL_ROOT, NULL, &pidl, 0, NULL)) && pidl)
                    PersNavigateOutside(m_psb, pidl);
                break;
            }
            case SYSACT_DEVMGR:
                ShellExecuteW(m_hWnd, NULL, L"mmc.exe", L"devmgmt.msc", NULL, SW_SHOWNORMAL);
                break;
            case SYSACT_REMOTE:
                ShellExecuteW(m_hWnd, NULL, L"rundll32.exe", L"shell32.dll,Control_RunDLL sysdm.cpl,,5", NULL, SW_SHOWNORMAL);
                break;
            case SYSACT_PROTECTION:
                ShellExecuteW(m_hWnd, NULL, L"rundll32.exe", L"shell32.dll,Control_RunDLL sysdm.cpl,,4", NULL, SW_SHOWNORMAL);
                break;
            case SYSACT_ADVANCED:
                ShellExecuteW(m_hWnd, NULL, L"rundll32.exe", L"shell32.dll,Control_RunDLL sysdm.cpl,,3", NULL, SW_SHOWNORMAL);
                break;
            case SYSACT_CHANGE:
                ShellExecuteW(m_hWnd, NULL, L"rundll32.exe", L"shell32.dll,Control_RunDLL sysdm.cpl,,1", NULL, SW_SHOWNORMAL);
                break;
            case SYSACT_LICENSE:
                /* page -2 of sysdm.cpl is the license dialog */
                ShellExecuteW(m_hWnd, NULL, L"rundll32.exe", L"shell32.dll,Control_RunDLL sysdm.cpl,,-2", NULL, SW_SHOWNORMAL);
                break;
            case SYSACT_SECURITY:
                ShellExecuteW(m_hWnd, NULL, L"control.exe", L"/name Microsoft.ActionCenter", NULL, SW_SHOWNORMAL);
                break;
            default:
                break;
        }
    }

    LRESULT OnCreate(UINT, WPARAM, LPARAM, BOOL &)
    {
        LoadArt();
        CreateFonts();
        Gather();
        return 0;
    }
    LRESULT OnDestroy(UINT, WPARAM, LPARAM, BOOL &)
    {
        DeleteArt();
        return 0;
    }
    LRESULT OnSize(UINT, WPARAM, LPARAM, BOOL &)
    {
        InvalidateRect(NULL, TRUE);
        return 0;
    }
    LRESULT OnEraseBkgnd(UINT, WPARAM, LPARAM, BOOL &) { return 1; }
    LRESULT OnPaint(UINT, WPARAM, LPARAM, BOOL &)
    {
        PAINTSTRUCT ps;
        RECT rc;
        HDC hdc = BeginPaint(&ps);
        GetClientRect(&rc);
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        Draw(mem, &rc);
        BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(&ps);
        return 0;
    }
    LRESULT OnMouseMove(UINT, WPARAM, LPARAM lParam, BOOL &)
    {
        POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
        int hot = HitTest(pt);
        if (hot >= 0 && !m_hits[hot].enabled)
            hot = -1;
        if (hot != m_hot)
        {
            m_hot = hot;
            InvalidateRect(NULL, FALSE);
        }
        return 0;
    }
    LRESULT OnLButtonUp(UINT, WPARAM, LPARAM lParam, BOOL &)
    {
        POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
        int hit = HitTest(pt);
        if (hit >= 0 && m_hits[hit].enabled)
            Activate(m_hits[hit].act);
        return 0;
    }
    /* Tab and Shift+Tab walk the links, Enter and Space activate. Returns FALSE when the key leaves the page. */
    BOOL HandleKey(UINT vk)
    {
        if (vk == VK_TAB)
        {
            BOOL back = GetKeyState(VK_SHIFT) < 0;
            int next = m_focus < 0 ? (back ? m_hitCount - 1 : 0) : m_focus + (back ? -1 : 1);
            if (next < 0 || next >= m_hitCount)
            {
                m_focus = -1;
                InvalidateRect(NULL, FALSE);
                return FALSE;
            }
            m_focus = next;
            InvalidateRect(NULL, FALSE);
            return TRUE;
        }
        if ((vk == VK_RETURN || vk == VK_SPACE) && m_focus >= 0 && m_focus < m_hitCount && m_hits[m_focus].enabled)
        {
            Activate(m_hits[m_focus].act);
            return TRUE;
        }
        if ((vk == VK_DOWN || vk == VK_RIGHT) && m_hitCount)
            return HandleKeyStep(1);
        if ((vk == VK_UP || vk == VK_LEFT) && m_hitCount)
            return HandleKeyStep(-1);
        return FALSE;
    }
    BOOL HandleKeyStep(int d)
    {
        int next = m_focus < 0 ? (d > 0 ? 0 : m_hitCount - 1) : (m_focus + d + m_hitCount) % m_hitCount;
        m_focus = next;
        InvalidateRect(NULL, FALSE);
        return TRUE;
    }
    LRESULT OnGetDlgCode(UINT, WPARAM, LPARAM, BOOL &) { return DLGC_WANTARROWS | DLGC_WANTTAB | DLGC_WANTCHARS; }
    LRESULT OnKeyDown(UINT, WPARAM wParam, LPARAM, BOOL &bHandled)
    {
        bHandled = HandleKey((UINT)wParam);
        return 0;
    }
    LRESULT OnFocusChange(UINT, WPARAM, LPARAM, BOOL &bHandled)
    {
        if (m_focus < 0 && m_hitCount)
            m_focus = 0;
        InvalidateRect(NULL, FALSE);
        bHandled = FALSE;
        return 0;
    }
    LRESULT OnSetCursor(UINT, WPARAM, LPARAM, BOOL &bHandled)
    {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(&pt);
        int hit = HitTest(pt);
        if (hit >= 0 && m_hits[hit].enabled)
        {
            SetCursor(LoadCursorW(NULL, IDC_HAND));
            return TRUE;
        }
        bHandled = FALSE;
        return 0;
    }

    BEGIN_COM_MAP(CSystemView)
    COM_INTERFACE_ENTRY_IID(IID_IShellView, IShellView)
    COM_INTERFACE_ENTRY_IID(IID_IOleWindow, IShellView)
    END_COM_MAP()

    /* as CPersonalizationView: the window keeps a reference until its final message */
    void OnFinalMessage(HWND) override
    {
        static_cast<IShellView *>(this)->Release();
    }

    BEGIN_MSG_MAP(CSystemView)
    MESSAGE_HANDLER(WM_CREATE, OnCreate)
    MESSAGE_HANDLER(WM_DESTROY, OnDestroy)
    MESSAGE_HANDLER(WM_SIZE, OnSize)
    MESSAGE_HANDLER(WM_ERASEBKGND, OnEraseBkgnd)
    MESSAGE_HANDLER(WM_PAINT, OnPaint)
    MESSAGE_HANDLER(WM_MOUSEMOVE, OnMouseMove)
    MESSAGE_HANDLER(WM_LBUTTONUP, OnLButtonUp)
    MESSAGE_HANDLER(WM_SETCURSOR, OnSetCursor)
    MESSAGE_HANDLER(WM_GETDLGCODE, OnGetDlgCode)
    MESSAGE_HANDLER(WM_KEYDOWN, OnKeyDown)
    MESSAGE_HANDLER(WM_SETFOCUS, OnFocusChange)
    MESSAGE_HANDLER(WM_KILLFOCUS, OnFocusChange)
    END_MSG_MAP()

public:
    DECLARE_WND_CLASS_EX(L"OrosiSystemPageView", CS_DBLCLKS, COLOR_WINDOW)

    CSystemView() :
        m_pidlRoot(NULL), m_fontText(NULL), m_fontLink(NULL), m_fontTitle(NULL), m_fontSection(NULL),
        m_hWordmark(NULL), m_hShield(NULL), m_dpi(96), m_hot(-1), m_focus(-1), m_hitCount(0), m_isDomain(FALSE)
    {
        ZeroMemory(&m_fs, sizeof(m_fs));
        m_edition[0] = m_version[0] = m_cpu[0] = m_mem[0] = m_systype[0] = m_touch[0] = UNICODE_NULL;
        m_compName[0] = m_fullName[0] = m_desc[0] = m_group[0] = UNICODE_NULL;
    }

    ~CSystemView()
    {
        DeleteArt();
        if (m_pidlRoot)
            ILFree(m_pidlRoot);
    }

    HRESULT Initialize(PCIDLIST_ABSOLUTE pidlRoot)
    {
        m_pidlRoot = ILClone(pidlRoot);
        return m_pidlRoot ? S_OK : E_OUTOFMEMORY;
    }

    // IOleWindow
    STDMETHOD(GetWindow)(HWND *lphwnd) override
    {
        if (!lphwnd)
            return E_POINTER;
        *lphwnd = m_hWnd;
        return S_OK;
    }
    STDMETHOD(ContextSensitiveHelp)(BOOL) override { return E_NOTIMPL; }

    // IShellView
    STDMETHOD(TranslateAccelerator)(MSG *pmsg) override
    {
        /* Explorer hands the keys of the focused view here first */
        if (pmsg && pmsg->message == WM_KEYDOWN && m_hWnd && (pmsg->hwnd == m_hWnd || ::IsChild(m_hWnd, pmsg->hwnd)) &&
            GetFocus() == m_hWnd && (pmsg->wParam == VK_TAB || pmsg->wParam == VK_RETURN || pmsg->wParam == VK_SPACE))
            return HandleKey((UINT)pmsg->wParam) ? S_OK : S_FALSE;
        return S_FALSE;
    }
    STDMETHOD(EnableModeless)(BOOL) override { return S_OK; }
    STDMETHOD(UIActivate)(UINT uState) override
    {
        if (uState != SVUIA_DEACTIVATE && m_hWnd)
            SetFocus();
        return S_OK;
    }
    STDMETHOD(Refresh)() override
    {
        if (m_hWnd)
        {
            Gather();
            InvalidateRect(NULL, TRUE);
        }
        return S_OK;
    }
    STDMETHOD(CreateViewWindow)(IShellView *, LPCFOLDERSETTINGS lpfs, IShellBrowser *psb, RECT *prcView, HWND *phWnd) override
    {
        HWND hParent = NULL;
        RECT rc = { 0, 0, 0, 0 };

        if (m_hWnd)
            return E_UNEXPECTED;
        if (!lpfs || !psb || !phWnd)
            return E_INVALIDARG;
        *phWnd = NULL;
        if (FAILED_UNEXPECTEDLY(psb->GetWindow(&hParent)) || !hParent)
            return E_FAIL;
        if (prcView)
            rc = *prcView;
        m_fs = *lpfs;
        m_psb = psb;
        Create(hParent, rc, NULL, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_TABSTOP);
        if (m_hWnd)
            static_cast<IShellView *>(this)->AddRef();
        if (!m_hWnd)
            return E_FAIL;
        *phWnd = m_hWnd;
        return S_OK;
    }
    STDMETHOD(DestroyViewWindow)() override
    {
        if (m_hWnd)
            DestroyWindow();
        m_psb.Release();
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
};

HRESULT SystemPage_CreateView(PCIDLIST_ABSOLUTE pidlRoot, REFIID riid, LPVOID *ppvOut)
{
    CComPtr<CSystemView> pView;
    HRESULT hr = ShellObjectCreator(pView);
    if (SUCCEEDED(hr))
        hr = pView->Initialize(pidlRoot);
    if (FAILED_UNEXPECTEDLY(hr))
        return hr;
    return pView->QueryInterface(riid, ppvOut);
}
