#include "edit.hpp"
#include <windowsx.h>
#include <commctrl.h>
#include <initguid.h>
#include <oleacc.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <thread>
#include <map>
#include <string_view>

namespace photos
{
namespace
{
enum
{
    Turn = 200,
    FlipX,
    FlipY,
    Aspect,
    Reset,
    Undo,
    Redo,
    SaveCopy,
    Overwrite,
    CancelEdit,
    ClearCrop,
    CropMode,
    AdjustMode,
    SaveMenu,
    Track = 220
};
constexpr UINT Saved = WM_APP + 21;
constexpr int templateId = 202;
struct Editor : EditSession
{
    Picture sourceImage;
    const Image &image;
    wstring path;
    bool dark, high = false, integrated = true;
    EditState current, initial, before;
    vector<EditState> past, future;
    wstring pending;
    bool initialized = false, finished = false;
    std::thread writer;
    bool adjusting = false, saving = false, sliding = false, dragging = false, moving = false;
    int dpi = 96, side = 0, cw = 0, ch = 0;
    POINT anchor{};
    RECT photo{};
    COLORREF base{}, fg{}, stage{}, hot{}, accent{};
    HBRUSH surface{};
    HFONT font{}, icons{};
    std::map<int, HWND> controls;
    vector<DWORD> cache, shaded;
    ComPtr<IAccPropServices> accessibility;
    EditState cached;
    int cacheW = 0, cacheH = 0;
    Editor(const Picture &i, const wstring &file, bool night, int degrees)
        : sourceImage(i), image(*i), path(file), dark(night)
    {
        current.turns = degrees / 90;
        current.selectAspect(image, 0);
        initial = current;
    }
    ~Editor()
    {
        if (writer.joinable())
            writer.join();
        DeleteObject(font);
        DeleteObject(icons);
        DeleteObject(surface);
    }
    int px(int n) const
    {
        return MulDiv(n, dpi, 96);
    }
    wstring label(int id) const
    {
        wchar_t buf[300]{};
        LoadString(GetModuleHandle(nullptr), id, buf, 300);
        return buf;
    }
    int width() const
    {
        return current.width(image);
    }
    int height() const
    {
        return current.height(image);
    }
    bool replaceable() const
    {
        auto ext = PathFindExtension(path.c_str());
        return (image.container == GUID_ContainerFormatPng && !_wcsicmp(ext, L".png")) ||
               (image.container == GUID_ContainerFormatJpeg &&
                (!_wcsicmp(ext, L".jpeg") || !_wcsicmp(ext, L".jpg")));
    }
    void error()
    {
        MessageBox(w, label(244).c_str(), L"Orosi Photos", MB_ICONWARNING);
    }
    void invalidate()
    {
        InvalidateRect(w, nullptr, FALSE);
    }
    wstring adjustmentText(int i) const
    {
        int value = current.adjustments[i];
        return i ? std::to_wstring(value) : std::format(L"{:.1f}°", value * .1);
    }
    void describeAdjustment(int i)
    {
        if (!accessibility)
            return;
        // Narrator reports the native trackbar position as a percentage, even for signed ranges.
        auto track = controls.at(Track + i);
        auto name = label(Track + i) + L" " + adjustmentText(i) + L". " + label(251);
        if (SUCCEEDED(accessibility->SetHwndPropStr(track, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                                                    PROPID_ACC_NAME, name.c_str())) &&
            GetFocus() == track)
            NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, track, OBJID_CLIENT, CHILDID_SELF);
    }
    void refresh()
    {
        for (int i = 0; i < 4; i++)
        {
            SendMessage(controls.at(Track + i), TBM_SETPOS, TRUE, current.adjustments[i]);
            describeAdjustment(i);
        }
        SendMessage(controls.at(Aspect), CB_SETCURSEL, current.aspect, 0);
        auto enable = [&](int id, bool enabled) {
            HWND button = controls.at(id);
            if (!enabled && GetFocus() == button && !saving)
                SetFocus(controls.at(adjusting ? AdjustMode : CropMode));
            EnableWindow(button, enabled);
        };
        enable(Undo, !saving && !past.empty());
        enable(Redo, !saving && !future.empty());
        enable(Reset, !saving && current != initial);
        invalidate();
    }
    void push(vector<EditState> &stack, EditState state)
    {
        if (stack.size() == 80)
            stack.erase(stack.begin());
        stack.push_back(state);
    }
    void changed(EditState old)
    {
        if (current != old)
        {
            push(past, old);
            future.clear();
        }
        refresh();
    }
    void finishSlider()
    {
        if (sliding)
        {
            sliding = false;
            changed(before);
        }
    }
    void history(bool undo)
    {
        auto &source = undo ? past : future;
        auto &dest = undo ? future : past;
        if (source.empty())
            return;
        push(dest, current);
        current = source.back();
        source.pop_back();
        refresh();
    }
    static LRESULT CALLBACK controlProc(HWND b, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref)
    {
        auto self = reinterpret_cast<Editor *>(ref);
        if (msg == WM_KEYDOWN && GetKeyState(VK_CONTROL) < 0 && (wp == 'Z' || wp == 'Y' || wp == 'S'))
        {
            PostMessage(self->w, WM_COMMAND,
                        wp == 'S'                                ? SaveCopy
                        : wp == 'Y' || GetKeyState(VK_SHIFT) < 0 ? Redo
                                                                 : Undo,
                        0);
            return 0;
        }
        if (msg == WM_MOUSEMOVE)
        {
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, b, 0};
            TrackMouseEvent(&t);
            InvalidateRect(b, nullptr, FALSE);
        }
        else if (msg == WM_MOUSELEAVE)
            InvalidateRect(b, nullptr, FALSE);
        return DefSubclassProc(b, msg, wp, lp);
    }
    void make(int id, PCWSTR kind, DWORD flags)
    {
        auto caption = label(id);
        HWND b = CreateWindowEx(0, kind, caption.c_str(), WS_VISIBLE | WS_CHILD | WS_TABSTOP | flags, 0, 0, 0, 0, w,
                                HMENU(INT_PTR(id)), GetModuleHandle(nullptr), nullptr);
        if (!b)
            throw E_FAIL;
        controls[id] = b;
        if (accessibility && id == Aspect)
            accessibility->SetHwndPropStr(b, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, PROPID_ACC_NAME,
                                          caption.c_str());
        SetWindowSubclass(b, controlProc, 1, DWORD_PTR(this));
    }
    void fonts()
    {
        if (icons)
            DeleteObject(icons);
        icons = CreateFont(-px(16), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                           L"Segoe MDL2 Assets");
        auto old = font;
        font = CreateFont(-px(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                          L"Segoe UI");
        for (auto [id, b] : controls)
            SendMessage(b, WM_SETFONT, WPARAM(font), TRUE);
        DeleteObject(old);
    }
    void colors()
    {
        HIGHCONTRAST hc{sizeof hc};
        SystemParametersInfo(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0);
        high = hc.dwFlags & HCF_HIGHCONTRASTON;
        base = high ? GetSysColor(COLOR_WINDOW) : dark ? RGB(34, 37, 44) : RGB(248, 249, 252);
        stage = high ? base : dark ? RGB(20, 22, 27) : RGB(228, 233, 240);
        fg = high ? GetSysColor(COLOR_WINDOWTEXT) : dark ? RGB(246, 248, 252) : RGB(24, 35, 44);
        hot = high ? GetSysColor(COLOR_BTNFACE) : dark ? RGB(59, 69, 83) : RGB(212, 225, 242);
        accent = high ? GetSysColor(COLOR_HIGHLIGHT) : RGB(0, 101, 173);
        if (surface)
            DeleteObject(surface);
        surface = CreateSolidBrush(base);
    }
    void init()
    {
        CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&accessibility));
        dpi = GetDpiForWindow(w);
        colors();
        SetWindowText(w, (label(42) + L"   ·   " + PathFindFileName(path.c_str())).c_str());
        for (int id :
             {CancelEdit, Undo, Redo, Reset, SaveMenu, CropMode, AdjustMode, Turn, FlipX, FlipY, ClearCrop})
            make(id, L"BUTTON", BS_OWNERDRAW);
        make(Aspect, L"COMBOBOX", CBS_DROPDOWNLIST | WS_VSCROLL);
        for (int i = 0; i < 11; i++)
        {
            PCWSTR ratios[] = {L"",      L"",       L"1 : 1",  L"4 : 3", L"3 : 4", L"3 : 2",
                               L"2 : 3", L"16 : 9", L"9 : 16", L"5 : 4", L"4 : 5"};
            auto text = i < 2 ? label(230 + i) : wstring(ratios[i]);
            SendMessage(controls.at(Aspect), CB_ADDSTRING, 0, LPARAM(text.c_str()));
        }
        for (int i = 0; i < 4; i++)
        {
            make(Track + i, TRACKBAR_CLASS, TBS_HORZ | TBS_NOTICKS | TBS_TOOLTIPS);
            int max = i ? 100 : 450;
            SendMessage(controls.at(Track + i), TBM_SETRANGE, TRUE, MAKELPARAM(-max, max));
            SendMessage(controls.at(Track + i), TBM_SETPAGESIZE, 0, 10);
        }
        fonts();
        layout();
        refresh();
        initialized = true;
    }
    void layout()
    {
        if (controls.size() != 16)
            return;
        RECT r;
        GetClientRect(w, &r);
        cw = r.right;
        ch = r.bottom;
        side = cw - px(284);
        int x = side + px(16), gap = px(6), span = px(252), half = (span - gap) / 2;
        auto place = [&](int id, int left, int top, int wide, int high) {
            MoveWindow(controls.at(id), left, top, wide, high, TRUE);
        };
        place(CancelEdit, px(12), px(9), px(90), px(36));
        bool compact = cw < px(860);
        place(Undo, px(112), px(9), px(compact ? 40 : 104), px(36));
        place(Redo, px(compact ? 158 : 222), px(9), px(compact ? 40 : 98), px(36));
        place(Reset, px(compact ? 204 : 326), px(9), px(110), px(36));
        place(SaveMenu, cw - px(captionWidth + 134), px(9), px(122), px(36));
        place(CropMode, x, px(68), half, px(44));
        place(AdjustMode, x + half + gap, px(68), half, px(44));
        for (int id : {CropMode, AdjustMode})
        {
            bool selected = adjusting == (id == AdjustMode);
            auto name = label(id) + (selected ? L", " + label(214) : L"");
            SetWindowText(controls.at(id), name.c_str());
        }
        place(Track, x, px(164), span, px(30));
        place(Turn, x, px(214), px(78), px(38));
        place(FlipX, x + px(84), px(214), px(81), px(38));
        place(FlipY, x + px(171), px(214), px(81), px(38));
        place(Aspect, x, px(302), half, px(320));
        place(ClearCrop, x + half + gap, px(297), half, px(36));
        for (int id : {Turn, FlipX, FlipY, Aspect, ClearCrop, Track})
            ShowWindow(controls.at(id), adjusting ? SW_HIDE : SW_SHOWNA);
        for (int i = 1; i < 4; ++i)
        {
            place(Track + i, x, px(164 + (i - 1) * 82), span, px(30));
            ShowWindow(controls.at(Track + i), adjusting ? SW_SHOWNA : SW_HIDE);
        }
        invalidate();
    }
    static void fill(HDC dc, RECT r, COLORREF c)
    {
        SetDCBrushColor(dc, c);
        FillRect(dc, &r, HBRUSH(GetStockObject(DC_BRUSH)));
    }
    void text(HDC dc, RECT r, const wstring &value, COLORREF ink, UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE)
    {
        auto old = SelectObject(dc, font);
        SetTextColor(dc, ink);
        SetBkMode(dc, TRANSPARENT);
        DrawText(dc, value.c_str(), -1, &r, flags | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, old);
    }
    void button(const DRAWITEMSTRUCT &b)
    {
        auto dc = b.hDC;
        auto r = b.rcItem;
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(b.hwndItem, &p);
        bool tab = b.CtlID == CropMode || b.CtlID == AdjustMode;
        bool selected = tab && adjusting == (b.CtlID == AdjustMode);
        bool primary = b.CtlID == SaveMenu || (high && selected), disabled = b.itemState & ODS_DISABLED,
             over = !disabled && PtInRect(&r, p);
        fill(dc, r, base);
        auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
        auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
        bool highlight = (b.itemState & ODS_SELECTED) || (primary && !disabled) || (high && over);
        SetDCBrushColor(dc, highlight ? accent : over || selected ? hot : tab ? base : stage);
        RoundRect(dc, 0, 0, r.right, r.bottom, px(12), px(12));
        SelectObject(dc, brush);
        SelectObject(dc, pen);
        COLORREF ink = disabled    ? (high ? GetSysColor(COLOR_GRAYTEXT) : RGB(133, 139, 151))
                       : highlight ? (high ? GetSysColor(COLOR_HIGHLIGHTTEXT) : RGB(255, 255, 255))
                                   : fg;
        RECT caption = r;
        if (selected)
            fill(dc, {r.right / 2 - px(16), r.bottom - px(4), r.right / 2 + px(16), r.bottom - px(1)},
                 high ? ink : accent);
        if (b.CtlID == Undo || b.CtlID == Redo || tab || b.CtlID == SaveMenu)
        {
            auto old = SelectObject(dc, icons);
            SetTextColor(dc, ink);
            SetBkMode(dc, TRANSPARENT);
            RECT icon{px(5), 0, px(27), r.bottom};
            auto glyph = b.CtlID == Undo         ? L"\uE7A7"
                         : b.CtlID == Redo       ? L"\uE7A6"
                         : b.CtlID == CropMode   ? L"\uE7A8"
                         : b.CtlID == AdjustMode ? L"\uE706"
                                                 : L"\uE70D";
            if (r.right == px(40))
                icon = r;
            if (b.CtlID == SaveMenu)
                OffsetRect(&icon, r.right - px(34), 0);
            DrawText(dc, glyph, 1, &icon, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, old);
            if (b.CtlID == SaveMenu)
                caption.right -= px(24);
            else
                caption.left += px(24);
        }
        if (r.right != px(40))
            text(dc, caption, label(b.CtlID), ink, DT_VCENTER | DT_SINGLELINE | DT_CENTER);
        if (b.itemState & ODS_FOCUS)
        {
            InflateRect(&r, -3, -3);
            DrawFocusRect(dc, &r);
        }
    }
    RECT selection() const
    {
        auto c = current.crop;
        auto X = [&](int v) { return photo.left + MulDiv(v, photo.right - photo.left, width()); };
        auto Y = [&](int v) { return photo.top + MulDiv(v, photo.bottom - photo.top, height()); };
        return {X(c.x), Y(c.y), X(c.x + c.w), Y(c.y + c.h)};
    }
    void paint(HDC dc)
    {
        RECT all{0, 0, cw, ch};
        fill(dc, all, base);
        if (integrated)
        {
            int left = px(cw < px(860) ? 326 : 448);
            int right = cw - (cw >= 2 * left + px(126) ? left : px(captionWidth + 146));
            text(dc, {left, 0, right, px(54)}, PathFindFileName(path.c_str()), fg,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        int x = side + px(16);
        fill(dc, {x, px(122), cw - px(16), px(123)}, hot);
        if (!adjusting)
            text(dc, {x, px(264), cw, px(294)}, label(Aspect), fg);
        for (int i = adjusting ? 1 : 0; i < (adjusting ? 4 : 1); i++)
        {
            int top = px(134 + std::max(0, i - 1) * 82);
            RECT r{x, top, cw - px(16), top + px(26)};
            text(dc, r, label(Track + i), fg);
            text(dc, r, adjustmentText(i), fg, DT_SINGLELINE | DT_RIGHT | DT_VCENTER);
        }
        auto c = current.crop;
        text(dc, {x, px(378), cw - px(12), ch - px(8)}, label(232), fg, DT_WORDBREAK);
        text(dc, {px(14), ch - px(42), side - px(10), ch},
             saving      ? label(233)
             : adjusting ? std::format(L"{} × {} px", c.w, c.h)
                         : std::format(L"{} × {} px   ·   {}", c.w, c.h, label(234)),
             fg);
        RECT area{0, px(54), side, ch - px(42)};
        fill(dc, area, stage);
        int aw = side - px(34), ah = area.bottom - area.top - px(34);
        if (aw <= 0 || ah <= 0)
            return;
        int iw = adjusting ? c.w : width(), ih = adjusting ? c.h : height();
        double factor = std::min(double(aw) / iw, double(ah) / ih);
        int pw = std::max(1, int(std::round(iw * factor))), ph = std::max(1, int(std::round(ih * factor)));
        int left = (side - pw) / 2, top = area.top + (area.bottom - area.top - ph) / 2;
        photo = {left, top, left + pw, top + ph};
        double down = std::max(1., std::sqrt(double(pw) * ph / 1000000.));
        int rw = std::max(1, int(pw / down)), rh = std::max(1, int(ph / down));
        auto signature = current;
        if (!adjusting)
            signature.crop = {};
        signature.aspect = 0;
        if (cacheW != rw || cacheH != rh || signature != cached)
        {
            cache = preview(image, current, rw, rh, adjusting);
            cached = signature;
            cacheW = rw;
            cacheH = rh;
        }
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(BITMAPINFOHEADER), rw, -rh, 1, 32, BI_RGB};
        auto pixels = cache.data();
        if (!adjusting && (c.w != width() || c.h != height()))
        {
            // Dim only the excluded pixels. Keep the resampled preview cached during drags.
            shaded = cache;
            int x0 = MulDiv(c.x, rw, width()), x1 = MulDiv(c.x + c.w, rw, width());
            int y0 = MulDiv(c.y, rh, height()), y1 = MulDiv(c.y + c.h, rh, height());
            for (int row = 0; row < rh; ++row)
            {
                auto line = shaded.data() + row * rw;
                bool inside = row >= y0 && row < y1;
                for (int j = 0; j < (inside ? x0 : rw); ++j)
                    line[j] = (line[j] >> 1) & 0x7f7f7f;
                if (inside)
                    for (int j = x1; j < rw; ++j)
                        line[j] = (line[j] >> 1) & 0x7f7f7f;
            }
            pixels = shaded.data();
        }
        StretchDIBits(dc, left, top, pw, ph, 0, 0, rw, rh, pixels, &bi, DIB_RGB_COLORS, SRCCOPY);
        if (adjusting)
            return;
        RECT box = selection();
        auto border = CreatePen(PS_SOLID, px(1), RGB(255, 255, 255));
        auto p = SelectObject(dc, border);
        auto b = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, box.left, box.top, box.right, box.bottom);
        // Rule-of-thirds guides from the moment Crop opens, as Windows Photos shows them.
        for (int i = 1; i <= 2; i++)
        {
            int dx = box.left + (box.right - box.left) * i / 3, dy = box.top + (box.bottom - box.top) * i / 3;
            MoveToEx(dc, dx, box.top, nullptr);
            LineTo(dc, dx, box.bottom);
            MoveToEx(dc, box.left, dy, nullptr);
            LineTo(dc, box.right, dy);
        }
        SelectObject(dc, p);
        DeleteObject(border);
        SelectObject(dc, b);
        for (auto a : {box.left, box.right})
            for (auto d : {box.top, box.bottom})
            {
                int l = px(5);
                fill(dc, {a - l, d - l, a + l, d + l}, RGB(255, 255, 255));
                --l;
                fill(dc, {a - l, d - l, a + l, d + l}, accent);
            }
    }

    POINT source(POINT p) const
    {
        return {std::clamp(MulDiv(p.x - photo.left, width(), photo.right - photo.left), 0, width()),
                std::clamp(MulDiv(p.y - photo.top, height(), photo.bottom - photo.top), 0, height())};
    }
    void start(POINT p)
    {
        RECT hit = photo;
        InflateRect(&hit, px(10), px(10));
        if (!PtInRect(&hit, p) || IsRectEmpty(&photo))
            return;
        finishSlider();
        before = current;
        anchor = source(p);
        dragging = true;
        moving = false;
        SetCapture(w);
        auto box = selection();
        auto c = current.crop;
        for (int right : {0, 1})
            for (int bottom : {0, 1})
            {
                if (std::abs(p.x - (right ? box.right : box.left)) <= px(12) &&
                    std::abs(p.y - (bottom ? box.bottom : box.top)) <= px(12))
                {
                    anchor = {c.x + (right ? 0 : c.w), c.y + (bottom ? 0 : c.h)};
                    return;
                }
            }
        moving = PtInRect(&box, p) && (c.w < width() || c.h < height());
    }
    void move(POINT p)
    {
        if (!dragging)
            return;
        POINT end = source(p);
        auto c = before.crop;
        if (moving)
        {
            c.x = std::clamp(c.x + int(end.x - anchor.x), 0, width() - c.w);
            c.y = std::clamp(c.y + int(end.y - anchor.y), 0, height() - c.h);
        }
        else
        {
            int dx = end.x - anchor.x, dy = end.y - anchor.y;
            if (!dx || !dy)
                return;
            c.w = std::abs(dx);
            c.h = std::abs(dy);
            double r = current.ratio(image);
            if (r > 0)
            {
                if (c.w > c.h * r)
                    c.w = std::max(1, int(std::round(c.h * r)));
                else
                    c.h = std::max(1, int(std::round(c.w / r)));
            }
            c.x = anchor.x - (dx < 0 ? c.w : 0);
            c.y = anchor.y - (dy < 0 ? c.h : 0);
        }
        current.crop = c;
        invalidate();
    }
    wstring choose()
    {
        ComPtr<IFileSaveDialog> dialog;
        checkHR(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)));
        COMDLG_FILTERSPEC types[] = {{L"PNG", L"*.png"}, {L"JPEG", L"*.jpg;*.jpeg"}};
        checkHR(dialog->SetFileTypes(2, types));
        checkHR(dialog->SetDefaultExtension(L"png"));
        checkHR(dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT |
                                   FOS_STRICTFILETYPES | FOS_NOTESTFILECREATE));
        dialog->SetTitle(label(237).c_str());
        ComPtr<IShellItem> parent;
        if (SUCCEEDED(SHCreateItemFromParsingName(folder(path).c_str(), nullptr, IID_PPV_ARGS(&parent))))
            dialog->SetFolder(parent.Get());
        wstring name = PathFindFileName(path.c_str());
        name.resize(name.find_last_of('.') == wstring::npos ? name.size() : name.find_last_of('.'));
        checkHR(dialog->SetFileName((name + L" - " + label(238)).c_str()));
        auto hr = dialog->Show(w);
        if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED))
            return {};
        checkHR(hr);
        ComPtr<IShellItem> item;
        checkHR(dialog->GetResult(&item));
        PWSTR file = nullptr;
        checkHR(item->GetDisplayName(SIGDN_FILESYSPATH, &file));
        wstring dest = file;
        CoTaskMemFree(file);
        auto ext = PathFindExtension(dest.c_str());
        if (PathFileExists(dest.c_str()) ||
            (_wcsicmp(ext, L".png") && _wcsicmp(ext, L".jpg") && _wcsicmp(ext, L".jpeg")))
        {
            MessageBox(w, label(239).c_str(), L"Orosi Photos", MB_ICONWARNING);
            return {};
        }
        return dest;
    }
    void save(bool replace)
    {
        if (replace)
        {
            if (!replaceable() || MessageBox(w, (label(236) + L"\n\n" + path).c_str(), L"Orosi Photos",
                                             MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES)
                return;
            pending = path;
        }
        else
        {
            pending = choose();
            if (pending.empty())
                return;
        }
        writer = std::thread([this, replace, state = current] {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(hr))
            {
                try
                {
                    exportImage(image, state, pending, replace);
                }
                catch (...)
                {
                    hr = E_FAIL;
                }
                CoUninitialize();
            }
            PostMessage(w, Saved, SUCCEEDED(hr), 0);
        });
        saving = true;
        for (auto [id, b] : controls)
            EnableWindow(b, FALSE);
        invalidate();
    }
    void finish(bool close)
    {
        if (!finished && PostMessage(GetParent(w), EditorFinished, 0, LPARAM(w)))
        {
            closeViewer = close;
            finished = true;
        }
    }
    void cancel(bool close)
    {
        if (!saving && !dragging && !finished &&
            (current == initial || MessageBox(w, label(235).c_str(), L"Orosi Photos",
                                              MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES))
            finish(close);
    }
    void command(int id, int code)
    {
        if (saving || dragging || finished)
            return;
        if (id == Aspect && code != CBN_SELCHANGE)
            return;
        if (id != Aspect && code != BN_CLICKED)
            return;
        finishSlider();
        auto old = current;
        switch (id)
        {
        case IDCANCEL:
        case CancelEdit:
            cancel(false);
            return;
        case CropMode:
        case AdjustMode:
            adjusting = id == AdjustMode;
            layout();
            return;
        case SaveMenu: {
            RECT r{};
            GetWindowRect(controls.at(SaveMenu), &r);
            auto copy = label(SaveCopy), overwrite = label(Overwrite);
            auto menu = CreatePopupMenu();
            if (!menu)
                throw E_FAIL;
            bool allowed = replaceable() && (current != initial || initial.turns != 0);
            AppendMenu(menu, MF_STRING, SaveCopy, copy.c_str());
            AppendMenu(menu, allowed ? MF_STRING : MF_GRAYED, Overwrite, overwrite.c_str());
            auto choice = TrackPopupMenu(menu, TPM_RIGHTALIGN | TPM_RETURNCMD | TPM_NONOTIFY, r.right, r.bottom, 0,
                                         w, nullptr);
            DestroyMenu(menu);
            if (choice == SaveCopy || (choice == Overwrite && allowed))
                save(choice == Overwrite);
            return;
        }
        case Turn:
            current.rotate(image);
            break;
        case FlipX:
        case FlipY:
            current.mirror(image, id == FlipX);
            break;
        case Aspect:
            current.selectAspect(image, int(SendMessage(controls.at(Aspect), CB_GETCURSEL, 0, 0)));
            break;
        case ClearCrop:
            current.selectAspect(image, 0);
            break;
        case Reset:
            current = initial;
            break;
        case Undo:
        case Redo:
            history(id == Undo);
            return;
        case SaveCopy:
        case Overwrite:
            save(id == Overwrite);
            return;
        default:
            return;
        }
        changed(old);
    }
    INT_PTR event(UINT msg, WPARAM wp, LPARAM lp)
    {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        switch (msg)
        {
        case WM_NCHITTEST:
            ScreenToClient(w, &p);
            if (integrated && p.y < px(54))
            {
                SetWindowLongPtr(w, DWLP_MSGRESULT, HTTRANSPARENT);
                return TRUE;
            }
            return FALSE;
        case WM_INITDIALOG:
            init();
            return TRUE;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
            colors();
            RedrawWindow(w, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
            return FALSE;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED)
                layout();
            return TRUE;
        case WM_DPICHANGED_AFTERPARENT: {
            dpi = GetDpiForWindow(w);
            fonts();
            layout();
            return TRUE;
        }
        case WM_ERASEBKGND:
            return TRUE;
        case WM_CTLCOLORSTATIC:
            SetTextColor(HDC(wp), fg);
            SetBkColor(HDC(wp), base);
            return INT_PTR(surface);
        case WM_DRAWITEM: {
            auto &b = *reinterpret_cast<DRAWITEMSTRUCT *>(lp);
            if (b.CtlType != ODT_BUTTON)
                return FALSE;
            button(b);
            opaqueHeader(b.hDC, b.rcItem.right, b.rcItem.bottom);
            return TRUE;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(w, &ps);
            HDC mem = CreateCompatibleDC(dc);
            auto bmp = CreateCompatibleBitmap(dc, cw, ch);
            auto old = SelectObject(mem, bmp);
            try
            {
                if (cw > 0 && ch > 0 && mem && bmp)
                {
                    paint(mem);
                    BitBlt(dc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
                    if (integrated)
                        opaqueHeader(dc, cw, px(54));
                }
            }
            catch (...)
            {
                fill(dc, ps.rcPaint, base);
            }
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(w, &ps);
            return TRUE;
        }
        case WM_COMMAND:
            command(LOWORD(wp), HIWORD(wp));
            return TRUE;
        case WM_DESTROY:
            if (accessibility)
                for (auto [id, b] : controls)
                    if (id == Aspect || id >= Track)
                        accessibility->ClearHwndProps(b, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                                                      &PROPID_ACC_NAME, 1);
            return TRUE;
        case WM_CLOSE:
            cancel(true);
            return TRUE;
        case WM_LBUTTONDOWN:
            if (!saving && !adjusting)
                start(p);
            return TRUE;
        case WM_MOUSEMOVE:
            move(p);
            return TRUE;
        case WM_LBUTTONUP:
            if (dragging)
            {
                move(p);
                ReleaseCapture();
            }
            return TRUE;
        case WM_CAPTURECHANGED:
            if (dragging)
            {
                dragging = false;
                changed(before);
            }
            return TRUE;
        case WM_HSCROLL: {
            if (saving || !lp)
                return FALSE;
            int i = GetDlgCtrlID(HWND(lp)) - Track;
            if (i < 0 || i > 3)
                return FALSE;
            if (!sliding)
            {
                before = current;
                sliding = true;
            }
            current.adjustments[i] = int(SendMessage(HWND(lp), TBM_GETPOS, 0, 0));
            invalidate();
            if (LOWORD(wp) != TB_THUMBTRACK)
                finishSlider();
            else
                describeAdjustment(i);
            return TRUE;
        }
        case Saved:
            writer.join();
            saving = false;
            if (wp)
            {
                result = pending;
                finish(false);
            }
            else
            {
                for (auto [id, b] : controls)
                    EnableWindow(b, TRUE);
                refresh();
                error();
            }
            return TRUE;
        }
        return FALSE;
    }
    static INT_PTR CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        auto e = reinterpret_cast<Editor *>(GetWindowLongPtr(hwnd, DWLP_USER));
        if (msg == WM_INITDIALOG)
        {
            e = reinterpret_cast<Editor *>(lp);
            SetWindowLongPtr(hwnd, DWLP_USER, lp);
            e->w = hwnd;
        }
        if (!e)
            return FALSE;
        try
        {
            return e->event(msg, wp, lp);
        }
        catch (...)
        {
            if (msg == WM_COMMAND)
                e->error();
            return TRUE;
        }
    }
};
} // namespace
std::shared_ptr<EditSession> editImage(HWND owner, const Picture &picture, const wstring &path, int angle,
                                       bool dark, bool integrated)
{
    auto e = std::make_shared<Editor>(picture, path, dark, angle);
    e->integrated = integrated;
    auto hwnd = CreateDialogParam(GetModuleHandle(nullptr), MAKEINTRESOURCE(templateId), owner, Editor::proc,
                                  LPARAM(e.get()));
    if (!hwnd || !e->initialized)
    {
        if (hwnd)
            DestroyWindow(hwnd);
        throw E_FAIL;
    }
    return e;
}
} // namespace photos
