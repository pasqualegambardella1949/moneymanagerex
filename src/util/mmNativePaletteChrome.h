#pragma once

#include "mmComboBoxPalette.h"

// Scoped, presentation-only Windows chrome. Native scrollbars deliberately
// retain their system renderer: painting over them fought the native tracking
// loop and produced two competing appearances.
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
#include <wx/msw/wrapwin.h>
#include <commctrl.h>
#include <oleacc.h>
#include <memory>
#include <cstring>

namespace mmNativePalette
{
inline COLORREF RGBColour(const wxColour& colour)
{
    return RGB(colour.Red(), colour.Green(), colour.Blue());
}

inline void Fill(HDC dc, const RECT& rect, COLORREF colour)
{
    ::SetDCBrushColor(dc, colour);
    ::FillRect(dc, &rect, reinterpret_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
}

// DWM can decline these preferences (e.g. on older Windows or a native
// popup that isn't composed). Do not clip the window or remove its style.
inline void RequestRoundedPopup(HWND hwnd)
{
    const HMODULE dwm = ::LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dwm)
        return;
    using SetAttribute = HRESULT (WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    const auto set = reinterpret_cast<SetAttribute>(::GetProcAddress(dwm, "DwmSetWindowAttribute"));
    if (set) {
        const DWORD corners = 3;
        const COLORREF noBorder = 0xFFFFFFFE;
        set(hwnd, 33, &corners, sizeof(corners));
        set(hwnd, 34, &noBorder, sizeof(noBorder));
    }
    ::FreeLibrary(dwm);
}

// The DWM border preference doesn't suppress a frame drawn by the native
// menu window itself. Recolour only that existing non-client strip. Keep the
// native popup shape, shadow, hit testing and menu loop intact.
inline void PaintPopupFrame(HWND hwnd, COLORREF colour)
{
    RECT window{}, client{};
    POINT p{};
    if (!::IsWindowVisible(hwnd) || !::GetWindowRect(hwnd, &window)
        || !::GetClientRect(hwnd, &client) || !::ClientToScreen(hwnd, &p))
        return;
    const LONG width = window.right - window.left, height = window.bottom - window.top;
    ::OffsetRect(&client, p.x - window.left, p.y - window.top);
    if (client.left < 0 || client.top < 0 || client.right > width || client.bottom > height
        || ::IsRectEmpty(&client))
        return;
    // Ignore unexpected wide non-client regions (e.g. a scrollbar or an
    // unrelated native style); this is just a narrow popup frame.
    if (client.left > 8 || client.top > 8 || width - client.right > 8
        || height - client.bottom > 8)
        return;
    HDC dc = ::GetWindowDC(hwnd);
    if (!dc)
        return;
    const int saved = ::SaveDC(dc);
    if (saved) {
        ::ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
        // Respect the OS's clip region; never change the actual window region.
        const RECT bounds{0, 0, width, height};
        Fill(dc, bounds, colour);
        ::RestoreDC(dc, saved);
    }
    ::ReleaseDC(hwnd, dc);
}

inline LRESULT CALLBACK PopupFrameProc(HWND hwnd, UINT msg, WPARAM wParam,
    LPARAM lParam, UINT_PTR id, DWORD_PTR data)
{
    if (msg == WM_NCDESTROY) {
        ::RemoveWindowSubclass(hwnd, PopupFrameProc, id);
        return ::DefSubclassProc(hwnd, msg, wParam, lParam);
    }
    if (msg != WM_NCPAINT && msg != WM_PAINT)
        return ::DefSubclassProc(hwnd, msg, wParam, lParam);
    const LRESULT result = ::DefSubclassProc(hwnd, msg, wParam, lParam);
    DWORD_PTR current{};
    if (::IsWindow(hwnd) && ::GetWindowSubclass(hwnd, PopupFrameProc, id, &current))
        PaintPopupFrame(hwnd, static_cast<COLORREF>(current));
    return result;
}

inline void ApplyPopupFrame(HWND hwnd, COLORREF colour)
{
    RequestRoundedPopup(hwnd);
    if (::SetWindowSubclass(hwnd, PopupFrameProc, 1, static_cast<DWORD_PTR>(colour)))
        PaintPopupFrame(hwnd, colour);
}

// Selection chrome is scoped to the navigator and settings selector. Keep
// the native control in charge of selection, focus, images, input and events.
// Use the native custom-draw HDC, never paint over scrollbars or tracking.
struct SelectionColours
{
    HWND control;
    bool tree;
    COLORREF active, inactive, hover, text;
};

inline COLORREF SelectionBackground(const SelectionColours& c, bool selected)
{
    return !selected ? c.hover : ::GetFocus() == c.control ? c.active : c.inactive;
}

inline void DrawTreeSelection(const NMCUSTOMDRAW& draw, const SelectionColours& c)
{
    const auto item = reinterpret_cast<HTREEITEM>(draw.dwItemSpec);
    if (!item || !draw.hdc || !::IsWindowEnabled(c.control))
        return;
    wchar_t text[2048]{};
    TVITEMW info{};
    info.mask = TVIF_TEXT | TVIF_STATE;
    info.hItem = item;
    info.stateMask = TVIS_SELECTED | TVIS_BOLD | TVIS_CUT;
    info.pszText = text;
    info.cchTextMax = static_cast<int>(sizeof(text) / sizeof(text[0]));
    if (!::SendMessageW(c.control, TVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&info))
        || (info.state & TVIS_CUT))
        return;
    const bool selected = (info.state & TVIS_SELECTED) != 0;
    if (!selected && !(draw.uItemState & CDIS_HOT))
        return;
    // TVM_GETITEMRECT takes the item handle in the first bytes of RECT.
    // Copy rather than type-pun; TRUE requests only the text label.
    RECT rect{};
    std::memcpy(&rect, &item, sizeof(item));
    if (!::SendMessageW(c.control, TVM_GETITEMRECT, TRUE, reinterpret_cast<LPARAM>(&rect))
        || ::IsRectEmpty(&rect))
        return;
    HDC dc = draw.hdc;
    const int saved = ::SaveDC(dc);
    if (!saved)
        return;
    ::IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
    const auto font = reinterpret_cast<HFONT>(::SendMessageW(c.control, WM_GETFONT, 0, 0));
    HFONT bold = nullptr;
    if (font) {
        LOGFONTW lf{};
        if ((info.state & TVIS_BOLD) && ::GetObjectW(font, sizeof(lf), &lf)) {
            lf.lfWeight = FW_BOLD;
            bold = ::CreateFontIndirectW(&lf);
        }
        ::SelectObject(dc, bold ? bold : font);
    }
    Fill(dc, rect, SelectionBackground(c, selected));
    ::SetTextColor(dc, c.text);
    ::SetBkMode(dc, TRANSPARENT);
    RECT label = rect;
    label.left += 2;
    ::DrawTextW(dc, text, -1, &label, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (selected && ::GetFocus() == c.control
        && !(::SendMessageW(c.control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
        ::DrawFocusRect(dc, &rect);
    ::RestoreDC(dc, saved);
    if (bold) ::DeleteObject(bold);
}

inline bool GetListItemRect(HWND list, int index, LONG kind, RECT& rect)
{
    rect.left = kind;
    return ::SendMessageW(list, LVM_GETITEMRECT, index, reinterpret_cast<LPARAM>(&rect))
        && !::IsRectEmpty(&rect);
}

inline void DrawSettingsSelection(const NMCUSTOMDRAW& draw, const SelectionColours& c)
{
    // wxListbook uses the icon view. Don't replace report-list drawing:
    // transactions have their own row attributes, colours and sort geometry.
    if (!draw.hdc || !::IsWindowEnabled(c.control)
        || (::GetWindowLongPtrW(c.control, GWL_STYLE) & LVS_TYPEMASK) != LVS_ICON)
        return;
    const int index = static_cast<int>(draw.dwItemSpec);
    const UINT state = static_cast<UINT>(::SendMessageW(c.control, LVM_GETITEMSTATE,
        index, LVIS_SELECTED | LVIS_FOCUSED | LVIS_CUT));
    const bool selected = (state & LVIS_SELECTED) != 0;
    if ((state & LVIS_CUT) || (!selected && !(draw.uItemState & CDIS_HOT)))
        return;

    RECT bounds{}, icon{}, label{};
    if (!GetListItemRect(c.control, index, LVIR_BOUNDS, bounds)
        || !GetListItemRect(c.control, index, LVIR_ICON, icon)
        || !GetListItemRect(c.control, index, LVIR_LABEL, label))
        return;
    wchar_t text[1024]{};
    LVITEMW item{};
    item.mask = LVIF_TEXT | LVIF_IMAGE;
    item.iItem = index;
    item.pszText = text;
    item.cchTextMax = static_cast<int>(sizeof(text) / sizeof(text[0]));
    const auto images = reinterpret_cast<HIMAGELIST>(::SendMessageW(c.control, LVM_GETIMAGELIST, LVSIL_NORMAL, 0));
    int iw{}, ih{};
    if (!::SendMessageW(c.control, LVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&item))
        || item.iImage < 0 || !images || !::ImageList_GetIconSize(images, &iw, &ih)
        || !iw || !ih)
        return;
    HDC dc = draw.hdc;
    const int saved = ::SaveDC(dc);
    if (!saved)
        return;
    ::IntersectClipRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom);
    Fill(dc, bounds, SelectionBackground(c, selected));
    ::ImageList_Draw(images, item.iImage, dc, (icon.left + icon.right - iw) / 2,
        (icon.top + icon.bottom - ih) / 2, ILD_TRANSPARENT);
    if (const auto font = reinterpret_cast<HFONT>(::SendMessageW(c.control, WM_GETFONT, 0, 0)))
        ::SelectObject(dc, font);
    ::SetTextColor(dc, c.text);
    ::SetBkMode(dc, TRANSPARENT);
    ::DrawTextW(dc, text, -1, &label, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (selected && (state & LVIS_FOCUSED) && ::GetFocus() == c.control
        && !(::SendMessageW(c.control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
        ::DrawFocusRect(dc, &bounds);
    ::RestoreDC(dc, saved);
}

// The parent receives NM_CUSTOMDRAW. Preserve wxWidgets' existing draw
// notifications and request the additional item postpaint stage only.
inline LRESULT CALLBACK SelectionParentProc(HWND hwnd, UINT msg, WPARAM wParam,
    LPARAM lParam, UINT_PTR id, DWORD_PTR data)
{
    auto* colours = reinterpret_cast<SelectionColours*>(data);
    if (msg == WM_NCDESTROY) {
        ::RemoveWindowSubclass(hwnd, SelectionParentProc, id);
        delete colours;
        return ::DefSubclassProc(hwnd, msg, wParam, lParam);
    }
    if (msg != WM_NOTIFY || !lParam)
        return ::DefSubclassProc(hwnd, msg, wParam, lParam);
    const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
    if (notification->hwndFrom != colours->control || notification->code != NM_CUSTOMDRAW)
        return ::DefSubclassProc(hwnd, msg, wParam, lParam);
    const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lParam);
    const auto stage = draw.dwDrawStage;
    const LRESULT base = ::DefSubclassProc(hwnd, msg, wParam, lParam);
    DWORD_PTR current{};
    if (!::IsWindow(hwnd) || !::GetWindowSubclass(hwnd, SelectionParentProc, id, &current)
        || current != data || (base & CDRF_SKIPDEFAULT))
        return base;
    if (stage == CDDS_PREPAINT)
        return base | CDRF_NOTIFYITEMDRAW;
    if (stage == CDDS_ITEMPREPAINT)
        return base | CDRF_NOTIFYPOSTPAINT;
    if (stage == CDDS_ITEMPOSTPAINT) {
        if (colours->tree)
            DrawTreeSelection(draw, *colours);
        else
            DrawSettingsSelection(draw, *colours);
    }
    return base;
}

inline LRESULT CALLBACK SelectionLifetimeProc(HWND hwnd, UINT msg, WPARAM wParam,
    LPARAM lParam, UINT_PTR id, DWORD_PTR data)
{
    if (msg == WM_NCDESTROY) {
        const auto parent = reinterpret_cast<HWND>(data);
        DWORD_PTR current{};
        if (::IsWindow(parent) && ::GetWindowSubclass(parent, SelectionParentProc, id, &current)
            && ::RemoveWindowSubclass(parent, SelectionParentProc, id))
            delete reinterpret_cast<SelectionColours*>(current);
        ::RemoveWindowSubclass(hwnd, SelectionLifetimeProc, id);
    }
    return ::DefSubclassProc(hwnd, msg, wParam, lParam);
}

inline void ApplySelection(wxWindow& control, const mmComboBoxPalette& palette, bool tree)
{
    if (!palette.UsesSelectionPalette() || control.GetLayoutDirection() == wxLayout_RightToLeft)
        return;
    const HWND hwnd = control.GetHWND();
    const HWND parent = hwnd ? ::GetParent(hwnd) : nullptr;
    if (!parent)
        return;
    const auto id = reinterpret_cast<UINT_PTR>(hwnd);
    DWORD_PTR existing{};
    if (::GetWindowSubclass(parent, SelectionParentProc, id, &existing))
        return;
    auto colours = std::make_unique<SelectionColours>(SelectionColours{hwnd, tree,
        RGBColour(palette.PaletteSelectionColour()),
        RGBColour(palette.PaletteInactiveSelectionColour()),
        RGBColour(palette.PaletteHoverColour()),
        RGBColour(palette.PaletteTextColour())});
    if (!::SetWindowSubclass(parent, SelectionParentProc, id, reinterpret_cast<DWORD_PTR>(colours.get())))
        return;
    if (!::SetWindowSubclass(hwnd, SelectionLifetimeProc, id, reinterpret_cast<DWORD_PTR>(parent))) {
        ::RemoveWindowSubclass(parent, SelectionParentProc, id);
        return;
    }
    colours.release();
    ::InvalidateRect(hwnd, nullptr, TRUE);
}

// wxListCtrl::SetHeaderAttr sets the HDC's background colour but the themed
// native header still paints the system background. Handle only the native
// header's custom-draw notifications; the header itself continues to own
// column dragging, sizing, click/keyboard notifications and layout.
struct HeaderColours
{
    COLORREF background, foreground, hover, separator;
};

inline bool DrawHeaderItem(HWND header, const NMCUSTOMDRAW& draw, const HeaderColours& colours)
{
    RECT rect{};
    const int index = static_cast<int>(draw.dwItemSpec);
    if (!::SendMessageW(header, HDM_GETITEMRECT, index, reinterpret_cast<LPARAM>(&rect))
        || ::IsRectEmpty(&rect))
        return false;
    wchar_t text[1024]{};
    HDITEMW item{};
    item.mask = HDI_TEXT | HDI_FORMAT | HDI_IMAGE;
    item.pszText = text;
    item.cchTextMax = static_cast<int>(sizeof(text) / sizeof(text[0]));
    if (!::SendMessageW(header, HDM_GETITEMW, index, reinterpret_cast<LPARAM>(&item))
        || (item.fmt & (HDF_OWNERDRAW | HDF_BITMAP)))
        return false;

    HDC dc = draw.hdc;
    const int saved = ::SaveDC(dc);
    if (!saved)
        return false;
    ::IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
    const bool active = (draw.uItemState & (CDIS_HOT | CDIS_SELECTED)) != 0;
    Fill(dc, rect, active ? colours.hover : colours.background);
    const RECT right{rect.right - 1, rect.top, rect.right, rect.bottom};
    const RECT bottom{rect.left, rect.bottom - 1, rect.right, rect.bottom};
    Fill(dc, right, colours.separator);
    Fill(dc, bottom, colours.separator);

    const LONG margin = wxMax(3L, (rect.bottom - rect.top) / 5);
    RECT content = rect;
    content.left += margin;
    content.right -= margin;
    // Preserve the actual sort image installed by ListBase::updateSortIcon.
    // Header image indices are native, not reconstructed from app state.
    if ((item.fmt & HDF_IMAGE) && item.iImage >= 0) {
        const auto images = reinterpret_cast<HIMAGELIST>(::SendMessageW(header, HDM_GETIMAGELIST, 0, 0));
        int iw{}, ih{};
        if (images && ::ImageList_GetIconSize(images, &iw, &ih)
            && content.right - content.left >= iw + margin) {
            const bool imageRight = (item.fmt & HDF_BITMAP_ON_RIGHT) != 0;
            const int x = imageRight ? content.right - iw : content.left;
            ::ImageList_Draw(images, item.iImage, dc, x,
                (rect.top + rect.bottom - ih) / 2, ILD_TRANSPARENT);
            if (imageRight) content.right -= iw + margin;
            else content.left += iw + margin;
        }
    }
    if ((item.fmt & (HDF_SORTUP | HDF_SORTDOWN)) && content.right - content.left > 11) {
        const LONG x = content.right - 4, y = (rect.top + rect.bottom) / 2;
        const LONG d = (item.fmt & HDF_SORTUP) ? -1 : 1;
        ::SelectObject(dc, ::GetStockObject(DC_PEN));
        ::SetDCPenColor(dc, colours.foreground);
        ::MoveToEx(dc, x - 3, y - d * 2, nullptr);
        ::LineTo(dc, x, y + d * 2);
        ::LineTo(dc, x + 3, y - d * 2);
        content.right -= 11;
    }
    if (!::IsRectEmpty(&content)) {
        const auto font = reinterpret_cast<HFONT>(::SendMessageW(header, WM_GETFONT, 0, 0));
        if (font) ::SelectObject(dc, font);
        ::SetTextColor(dc, colours.foreground);
        ::SetBkMode(dc, TRANSPARENT);
        const UINT alignment = (item.fmt & HDF_JUSTIFYMASK) == HDF_RIGHT ? DT_RIGHT
            : (item.fmt & HDF_JUSTIFYMASK) == HDF_CENTER ? DT_CENTER : DT_LEFT;
        ::DrawTextW(dc, text, -1, &content,
            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | alignment);
    }
    ::RestoreDC(dc, saved);
    return true;
}

inline void DrawHeaderRemainder(HWND header, HDC dc, COLORREF colour)
{
    RECT client{};
    if (!::GetClientRect(header, &client))
        return;
    const int saved = ::SaveDC(dc);
    if (!saved)
        return;
    const int count = static_cast<int>(::SendMessageW(header, HDM_GETITEMCOUNT, 0, 0));
    if (count < 0) {
        ::RestoreDC(dc, saved);
        return;
    }
    for (int i = 0; i < count; ++i) {
        RECT rect{};
        // If geometry is unavailable, don't risk covering a real column.
        if (!::SendMessageW(header, HDM_GETITEMRECT, i, reinterpret_cast<LPARAM>(&rect))) {
            ::RestoreDC(dc, saved);
            return;
        }
        ::ExcludeClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
    }
    Fill(dc, client, colour);
    ::RestoreDC(dc, saved);
}

// A header's custom-draw HDC can be clipped to the actual items, or its
// native theme can subsequently paint the unused band. After the header's
// own WM_PAINT completes, use its client DC to fill the non-item area only.
// Never touch the list's client contents or non-client scrollbar.
inline LRESULT CALLBACK HeaderRemainderProc(HWND hwnd, UINT msg, WPARAM wParam,
    LPARAM lParam, UINT_PTR id, DWORD_PTR data)
{
    if (msg == WM_NCDESTROY) {
        ::RemoveWindowSubclass(hwnd, HeaderRemainderProc, id);
        return ::DefSubclassProc(hwnd, msg, wParam, lParam);
    }
    if (msg != WM_PAINT)
        return ::DefSubclassProc(hwnd, msg, wParam, lParam);
    const LRESULT result = ::DefSubclassProc(hwnd, msg, wParam, lParam);
    DWORD_PTR current{};
    if (::IsWindow(hwnd) && ::IsWindowVisible(hwnd)
        && ::GetWindowSubclass(hwnd, HeaderRemainderProc, id, &current) && current == data) {
        if (HDC dc = ::GetDC(hwnd)) {
            DrawHeaderRemainder(hwnd, dc, static_cast<COLORREF>(current));
            ::ReleaseDC(hwnd, dc);
        }
    }
    return result;
}

inline LRESULT CALLBACK ListHeaderProc(HWND hwnd, UINT msg, WPARAM wParam,
    LPARAM lParam, UINT_PTR id, DWORD_PTR data)
{
    if (msg == WM_NCDESTROY) {
        ::RemoveWindowSubclass(hwnd, ListHeaderProc, id);
        delete reinterpret_cast<HeaderColours*>(data);
        return ::DefSubclassProc(hwnd, msg, wParam, lParam);
    }
    if (msg == WM_NOTIFY && lParam) {
        const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
        const auto header = reinterpret_cast<HWND>(::SendMessageW(hwnd, LVM_GETHEADER, 0, 0));
        if (header && notification->hwndFrom == header && notification->code == NM_CUSTOMDRAW) {
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lParam);
            const auto& colours = *reinterpret_cast<const HeaderColours*>(data);
            switch (draw.dwDrawStage) {
                case CDDS_PREPAINT:
                    return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
                case CDDS_ITEMPREPAINT:
                    if (DrawHeaderItem(header, draw, colours))
                        return CDRF_SKIPDEFAULT;
                    break;
                case CDDS_POSTPAINT:
                    DrawHeaderRemainder(header, draw.hdc, colours.background);
                    return CDRF_DODEFAULT;
                default:
                    break;
            }
        }
    }
    return ::DefSubclassProc(hwnd, msg, wParam, lParam);
}

inline void ApplyListHeader(wxWindow& list, const mmComboBoxPalette& palette)
{
    wxColour background, foreground, hover, separator;
    if (!palette.ResolveListHeaderColours(background, foreground, hover, separator))
        return;
    const HWND hwnd = list.GetHWND();
    if (!hwnd)
        return;
    const auto header = reinterpret_cast<HWND>(::SendMessageW(hwnd, LVM_GETHEADER, 0, 0));
    DWORD_PTR existing{};
    if (!header || ::GetWindowSubclass(hwnd, ListHeaderProc, 1, &existing))
        return;
    auto colours = std::make_unique<HeaderColours>(HeaderColours{
        RGBColour(background),
        RGBColour(foreground),
        RGBColour(hover),
        RGBColour(separator)
    });
    if (::SetWindowSubclass(hwnd, ListHeaderProc, 1, reinterpret_cast<DWORD_PTR>(colours.get()))) {
        colours.release();
        ::SetWindowSubclass(header, HeaderRemainderProc, 1,
            static_cast<DWORD_PTR>(RGBColour(background)));
        ::InvalidateRect(header, nullptr, TRUE);
    }
}
}
#endif
