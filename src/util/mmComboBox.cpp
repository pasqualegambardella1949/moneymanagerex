/*******************************************************
 Copyright (C) 2014 Gabriele-V
 Copyright (C) 2015, 2016, 2020, 2022 Nikolay Akimov
 Copyright (C) 2022, 2023 Mark Whalley (mark@ipx.co.uk)
 Copyright (C) 2025, 2026 Klaus Wich

 This program is free software; you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation; either version 2 of the License, or
 (at your option) any later version.

 This program is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with this program; if not, write to the Free Software
 Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 ********************************************************/

#include "mmComboBox.h"

#include "base/_constants.h"
#include "_util.h"
#include "model/CurrencyModel.h"
#include "model/AccountModel.h"
#include "model/CategoryModel.h"
#include "model/PayeeModel.h"

#include "manager/CategoryManager.h"
#include "manager/PayeeManager.h"

#include "mmImage.h"
#include <cmath>
#include <memory>

#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
#include <wx/msw/wrapwin.h>

namespace
{
COLORREF paletteRGB(const wxColour& colour)
{
    return RGB(colour.Red(), colour.Green(), colour.Blue());
}

wxColour paletteBlend(const wxColour& from, const wxColour& to, int percent)
{
    const auto mix = [percent](int a, int b) {
        return (a * (100 - percent) + b * percent) / 100;
    };
    return wxColour(mix(from.Red(), to.Red()), mix(from.Green(), to.Green()),
        mix(from.Blue(), to.Blue()));
}

double paletteLuminance(const wxColour& colour)
{
    const auto channel = [](unsigned char c) {
        const double n = c / 255.0;
        return n <= 0.04045 ? n / 12.92 : std::pow((n + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(colour.Red()) + 0.7152 * channel(colour.Green())
        + 0.0722 * channel(colour.Blue());
}

bool paletteHasContrast(const wxColour& text, const wxColour& bg)
{
    const double a = paletteLuminance(text);
    const double b = paletteLuminance(bg);
    return ((a > b ? a : b) + 0.05) / ((a > b ? b : a) + 0.05) >= 4.5;
}

void paletteFill(HDC dc, const RECT& rect, const wxColour& colour)
{
    ::SetDCBrushColor(dc, paletteRGB(colour));
    ::FillRect(dc, &rect, reinterpret_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
}
}
#endif

mmComboBoxPalette::mmComboBoxPalette([[maybe_unused]] bool requested,
    [[maybe_unused]] bool inputControls, [[maybe_unused]] bool actionControls)
{
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
    if (!requested || !isNativeDarkAppearanceEnabled()
        || !(actionControls ? mmImage::customActionRenderingEnabled()
            : inputControls ? mmImage::customControlRenderingEnabled()
                            : mmImage::customComboRenderingEnabled()))
        return;

    HIGHCONTRASTW contrast = {};
    contrast.cbSize = sizeof(contrast);
    if (!::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)
        || (contrast.dwFlags & HCF_HIGHCONTRASTON))
        return;

    m_field = mmImage::explicitThemeColour(mmImage::COLOR_TEXTCONTROL);
    m_text = mmImage::explicitThemeColour(mmImage::COLOR_TEXTCONTROL_FONT);
    m_popup = mmImage::explicitThemeColour(mmImage::COLOR_LISTPANEL);
    m_selected = mmImage::explicitThemeColour(mmImage::COLOR_LISTTOTAL);
    m_button = mmImage::explicitThemeColour(mmImage::COLOR_BUTTON);
    m_border = mmImage::explicitThemeColour(mmImage::COLOR_LISTBORDER);

    if (!m_field.IsOk() || !m_text.IsOk() || !m_popup.IsOk()
        || !m_selected.IsOk() || !m_button.IsOk() || !m_border.IsOk())
        return;

    if (!paletteHasContrast(m_text, m_field) || !paletteHasContrast(m_text, m_popup)
        || !paletteHasContrast(m_text, m_selected) || !paletteHasContrast(m_text, m_button))
        return;

    // A separate selection palette must not alter dashboard totals or the
    // old colour mapping for themes without these optional metadata values.
    const auto active = mmImage::explicitThemeColour(mmImage::COLOR_SELECTION_ACTIVE);
    const auto inactive = mmImage::explicitThemeColour(mmImage::COLOR_SELECTION_INACTIVE);
    const auto hover = mmImage::explicitThemeColour(mmImage::COLOR_SELECTION_HOVER);
    m_inactiveSelection = m_selected;
    m_hover = m_selected;
    if (active.IsOk() && inactive.IsOk() && hover.IsOk()
        && paletteHasContrast(m_text, active) && paletteHasContrast(m_text, inactive)
        && paletteHasContrast(m_text, hover)) {
        m_selected = active;
        m_inactiveSelection = inactive;
        m_hover = hover;
        m_explicitSelection = true;
    }

    m_disabled = paletteBlend(m_field, m_popup, 50);
    m_disabledText = paletteBlend(m_text, m_disabled, 35);
    m_customFrame = mmImage::customControlRenderingEnabled();
    m_enabled = true;
#endif
}

wxColour mmComboBoxPalette::FrameColour(bool enabled, bool focused, bool hot) const
{
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
    if (!enabled)
        return paletteBlend(m_border, m_popup, 45);
    if (focused)
        return m_explicitSelection ? paletteBlend(m_selected, m_text, 35)
                                   : paletteBlend(m_border, m_text, 65);
    if (hot)
        return paletteBlend(m_border, m_text, m_explicitSelection ? 15 : 30);
#else
    (void)enabled; (void)focused; (void)hot;
#endif
    return m_border;
}

void mmComboBoxPalette::ApplyComboPalette(wxWindow& control) const
{
    if (!m_enabled)
        return;
    control.SetBackgroundColour(m_field);
    control.SetForegroundColour(m_text);
    control.Refresh();
}

wxChoice* mmCreatePaletteChoice(wxWindow* parent, wxWindowID id)
{
    // Do not change the class or creation path of legacy choices.
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
    auto choice = std::make_unique<mmPaletteCombo<wxChoice>>(true);
    if (choice->UsesComboPalette()
        && choice->Create(parent, id, wxDefaultPosition, wxDefaultSize, 0, nullptr)) {
        choice->ApplyComboPalette(*choice);
        return choice.release();
    }
#endif
    return new wxChoice(parent, id);
}

wxChoice* mmCreatePaletteChoice(wxWindow* parent, wxWindowID id,
    const wxPoint& pos, const wxSize& size, const wxArrayString& choices)
{
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
    auto choice = std::make_unique<mmPaletteCombo<wxChoice>>(true);
    if (choice->UsesComboPalette() && choice->Create(parent, id, pos, size, choices)) {
        choice->ApplyComboPalette(*choice);
        return choice.release();
    }
#endif
    return new wxChoice(parent, id, pos, size, choices);
}

wxComboBox* mmCreatePaletteCombo(wxWindow* parent, wxWindowID id, const wxString& value,
    const wxPoint& pos, const wxSize& size, const wxArrayString& choices)
{
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
    auto combo = std::make_unique<mmPaletteCombo<wxComboBox>>(true);
    if (combo->UsesComboPalette() && combo->Create(parent, id, value, pos, size, choices)) {
        combo->ApplyComboPalette(*combo);
        return combo.release();
    }
#endif
    return new wxComboBox(parent, id, value, pos, size, choices);
}

#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
bool mmComboBoxPalette::ResolveListHeaderColours(wxColour& background,
    wxColour& foreground, wxColour& hover, wxColour& separator) const
{
    const wxColour explicitBackground = mmImage::explicitThemeColour(mmImage::COLOR_LISTHEADER);
    const wxColour explicitForeground = mmImage::explicitThemeColour(mmImage::COLOR_LISTHEADER_FONT);
    if (explicitBackground.IsOk() && explicitForeground.IsOk()
        && paletteHasContrast(explicitForeground, explicitBackground)) {
        HIGHCONTRASTW contrast{};
        contrast.cbSize = sizeof(contrast);
        if (!::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)
            || (contrast.dwFlags & HCF_HIGHCONTRASTON))
            return false;
        background = explicitBackground;
        foreground = explicitForeground;
        hover = mmImage::explicitThemeColour(mmImage::COLOR_LISTHEADER_HOVER);
        if (!hover.IsOk() || !paletteHasContrast(foreground, hover)) {
            hover = paletteBlend(background, foreground, 10);
            if (!paletteHasContrast(foreground, hover))
                hover = background;
        }
        separator = mmImage::explicitThemeColour(mmImage::COLOR_LISTHEADER_BORDER);
        if (!separator.IsOk())
            separator = paletteBlend(background, foreground, 20);
        return true;
    }

    // Keep the validated legacy fallback for older opted-in themes.
    // Ordinary themes continue through the platform's stock list header.
    if (!m_enabled)
        return false;
    background = m_button;
    foreground = m_text;
    hover = m_selected;
    separator = FrameColour(true, false, false);
    return true;
}

WXDWORD mmComboBoxPalette::PaletteStyle(WXDWORD style) const
{
    // CBS_HASSTRINGS is essential: the native item strings and client data
    // must continue to be managed by wxChoice/wxComboBox.
    return m_enabled ? style | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS : style;
}

bool mmComboBoxPalette::MeasurePaletteItem(wxChoice& control, WXMEASUREITEMSTRUCT* item) const
{
    auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(item);
    const wxWindow* window = control.GetHandle() ? &control : control.GetParent();
    if (!window || !measure)
        return false;
    measure->itemHeight = window->GetCharHeight() + window->FromDIP(2);
    return true;
}

bool mmComboBoxPalette::DrawPaletteItem(wxChoice& control, WXDRAWITEMSTRUCT* item) const
{
    const auto* draw = reinterpret_cast<const DRAWITEMSTRUCT*>(item);
    if (!draw || (draw->CtlType != ODT_COMBOBOX && draw->CtlType != ODT_LISTBOX) || !draw->hDC)
        return false;

    const bool field = (draw->itemState & ODS_COMBOBOXEDIT) != 0;
    const bool disabled = !control.IsEnabled() || (draw->itemState & ODS_DISABLED);
    const bool selected = (draw->itemState & ODS_SELECTED) != 0;
    const wxColour& bg = disabled ? m_disabled : field ? m_field
        : selected ? m_selected : m_popup;
    const wxColour& fg = disabled ? m_disabledText : m_text;

    const int saved = ::SaveDC(draw->hDC);
    if (!saved)
        return false;
    paletteFill(draw->hDC, draw->rcItem, bg);
    ::SetTextColor(draw->hDC, paletteRGB(fg));
    ::SetBkMode(draw->hDC, TRANSPARENT);
    if (const auto font = reinterpret_cast<HFONT>(
            ::SendMessageW(control.GetHWND(), WM_GETFONT, 0, 0)))
        ::SelectObject(draw->hDC, font);

    // Empty choices can receive a draw with itemID == UINT(-1).
    if (draw->itemID < control.GetCount()) {
        const wxString text = control.GetString(draw->itemID);
        RECT rect = draw->rcItem;
        rect.left += control.FromDIP(3);
        rect.right -= control.FromDIP(2);
        ::DrawTextW(draw->hDC, text.wc_str(), -1, &rect,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    if (!disabled && (draw->itemState & ODS_FOCUS)
        && !(draw->itemState & ODS_NOFOCUSRECT))
        ::DrawFocusRect(draw->hDC, &draw->rcItem);
    ::RestoreDC(draw->hDC, saved);
    return true;
}

bool mmComboBoxPalette::HandlePaletteMessage(wxChoice& control, WXUINT msg,
    WXWPARAM wParam, WXLPARAM lParam, WXLRESULT& result) const
{
    // Windows can send list-box draw messages to the combo itself, rather
    // than to the combo's parent. Handle only its own popup list.
    if (msg == WM_DRAWITEM) {
        auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        COMBOBOXINFO info = {};
        info.cbSize = sizeof(info);
        if (draw && draw->CtlType == ODT_LISTBOX
            && ::GetComboBoxInfo(control.GetHWND(), &info) && draw->hwndItem == info.hwndList
            && DrawPaletteItem(control, reinterpret_cast<WXDRAWITEMSTRUCT*>(draw))) {
            result = TRUE;
            return true;
        }
    }

    if (msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORLISTBOX) {
        HDC dc = reinterpret_cast<HDC>(wParam);
        if (!dc)
            return false;
        const HWND child = reinterpret_cast<HWND>(lParam);
        const bool disabled = !control.IsEnabled() || (child && !::IsWindowEnabled(child));
        const wxColour& bg = disabled ? m_disabled
            : msg == WM_CTLCOLORLISTBOX ? m_popup : m_field;
        const wxColour& fg = disabled ? m_disabledText : m_text;
        ::SetBkColor(dc, paletteRGB(bg));
        ::SetTextColor(dc, paletteRGB(fg));
        ::SetDCBrushColor(dc, paletteRGB(bg));
        // A stock brush has no per-control allocation or shared mutable
        // brush lifetime. Its colour belongs to the supplied device context.
        result = reinterpret_cast<WXLRESULT>(::GetStockObject(DC_BRUSH));
        return true;
    }

    // Request a native repaint of the button when its state changes.
    // Do not intercept or synthesize mouse/keyboard/choice events.
    if (msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE || msg == WM_LBUTTONDOWN
        || msg == WM_LBUTTONUP || msg == WM_ENABLE || msg == WM_SETFOCUS
        || msg == WM_KILLFOCUS || msg == CB_SHOWDROPDOWN) {
        COMBOBOXINFO info = {};
        info.cbSize = sizeof(info);
        const HWND hwnd = control.GetHWND();
        if (hwnd && ::GetComboBoxInfo(hwnd, &info))
            ::InvalidateRect(hwnd, &info.rcButton, FALSE);
    }
    return false;
}

bool mmComboBoxPalette::PaintsPaletteFrame(WXUINT msg) const
{
    return msg == WM_NCPAINT || msg == WM_PAINT;
}

void mmComboBoxPalette::RequestPaletteFrame(wxWindow& control, WXUINT msg) const
{
    const HWND hwnd = control.GetHWND();
    if (!hwnd)
        return;

    if (msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE) {
        const bool hot = msg == WM_MOUSEMOVE;
        if (hot == m_frameHot)
            return;
        m_frameHot = hot;
        if (hot) {
            TRACKMOUSEEVENT track = { sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd, 0 };
            ::TrackMouseEvent(&track);
        }
    }
    else if (msg != WM_ENABLE && msg != WM_SETFOCUS && msg != WM_KILLFOCUS
        && msg != CB_SHOWDROPDOWN)
        return;

    ::RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_NOCHILDREN);
}

void mmComboBoxPalette::PaintPaletteFrame(wxWindow& control, bool combo) const
{
    const HWND hwnd = control.GetHWND();
    RECT window = {}, client = {};
    if (!hwnd || !::GetWindowRect(hwnd, &window) || !::GetClientRect(hwnd, &client))
        return;

    // Limit painting to the existing non-client border for text edits. The
    // combo's native border can also occupy the outer pixel of its client area.
    POINT clientOrigin = { client.left, client.top };
    if (!::ClientToScreen(hwnd, &clientOrigin))
        return;
    const int width = window.right - window.left;
    const int height = window.bottom - window.top;
    const int borderX = clientOrigin.x - window.left;
    const int borderY = clientOrigin.y - window.top;
    const int desired = wxMax(1, control.FromDIP(2));
    const int thickness = combo ? wxMin(desired, wxMax(1, wxMin(borderX, borderY)))
                                : wxMin(desired, wxMin(borderX, borderY));
    if (thickness <= 0 || width <= thickness * 2 || height <= thickness * 2)
        return;

    POINT cursor = {};
    const bool hot = ::GetCursorPos(&cursor) && ::PtInRect(&window, cursor);
    const HWND focus = ::GetFocus();
    const bool focused = focus == hwnd || (focus && ::IsChild(hwnd, focus));
    const wxColour colour = FrameColour(control.IsEnabled(), focused, hot);
    HDC dc = ::GetWindowDC(hwnd);
    if (!dc)
        return;
    const int saved = ::SaveDC(dc);
    if (saved) {
        if (combo) {
            // The themed combo can draw a second inset grey outline wholly
            // inside its client area. Paint only the chrome around the
            // native item/edit and button rectangles, not their contents.
            COMBOBOXINFO info{};
            info.cbSize = sizeof(info);
            if (::GetComboBoxInfo(hwnd, &info) && !::IsRectEmpty(&info.rcItem)
                && !::IsRectEmpty(&info.rcButton)
                && info.rcItem.left >= client.left && info.rcItem.top >= client.top
                && info.rcItem.right <= client.right && info.rcItem.bottom <= client.bottom
                && info.rcButton.left >= client.left && info.rcButton.top >= client.top
                && info.rcButton.right <= client.right && info.rcButton.bottom <= client.bottom) {
                const int inner = ::SaveDC(dc);
                if (inner) {
                    const LONG dx = clientOrigin.x - window.left;
                    const LONG dy = clientOrigin.y - window.top;
                    ::ExcludeClipRect(dc, info.rcItem.left + dx, info.rcItem.top + dy,
                        info.rcItem.right + dx, info.rcItem.bottom + dy);
                    ::ExcludeClipRect(dc, info.rcButton.left + dx, info.rcButton.top + dy,
                        info.rcButton.right + dx, info.rcButton.bottom + dy);
                    // The button renderer may also have painted its gap.
                    // Filling it with the same idle field colour is seamless.
                    RECT band{dx, dy, dx + client.right, dy + client.bottom};
                    paletteFill(dc, band, PaletteFieldColour(control.IsEnabled()));
                    ::RestoreDC(dc, inner);
                }
            }
        }
        const RECT top = { 0, 0, width, thickness };
        const RECT bottom = { 0, height - thickness, width, height };
        const RECT left = { 0, thickness, thickness, height - thickness };
        const RECT right = { width - thickness, thickness, width, height - thickness };
        paletteFill(dc, top, colour);
        paletteFill(dc, bottom, colour);
        paletteFill(dc, left, colour);
        paletteFill(dc, right, colour);
        ::RestoreDC(dc, saved);
    }
    ::ReleaseDC(hwnd, dc);
}

bool mmComboBoxPalette::PaintsPaletteButton(WXUINT msg) const
{
    return msg == WM_PAINT || msg == WM_PRINTCLIENT;
}

void mmComboBoxPalette::PaintPaletteButton(wxChoice& control, WXUINT msg, WXWPARAM wParam) const
{
    const HWND hwnd = control.GetHWND();
    COMBOBOXINFO info = {};
    info.cbSize = sizeof(info);
    if (!hwnd || !::GetComboBoxInfo(hwnd, &info))
        return;

    RECT rect = info.rcButton, client{};
    if (!::GetClientRect(hwnd, &client))
        return;
    // Repaint the entire button edge, including the small native gap
    // between the edit/item and the arrow. Never enter the text/item area.
    if (info.rcItem.right > client.left && info.rcItem.right <= rect.left
        && rect.left - info.rcItem.right <= control.FromDIP(8))
        rect.left = info.rcItem.right;
    if (!::IntersectRect(&rect, &rect, &client) || ::IsRectEmpty(&rect))
        return;

    const bool enabled = control.IsEnabled();
    POINT cursor = {};
    const bool hot = enabled && ::GetCursorPos(&cursor) && ::ScreenToClient(hwnd, &cursor)
        && ::PtInRect(&info.rcButton, cursor);
    const bool dropped = enabled && ::SendMessageW(hwnd, CB_GETDROPPEDSTATE, 0, 0);
    const wxColour& bg = !enabled ? m_disabled : (hot || dropped) ? m_selected : m_field;
    const wxColour& fg = enabled ? m_text : m_disabledText;

    HDC dc = msg == WM_PRINTCLIENT ? reinterpret_cast<HDC>(wParam) : ::GetDC(hwnd);
    if (!dc)
        return;
    const int saved = ::SaveDC(dc);
    if (saved) {
        paletteFill(dc, rect, bg);
        // The idle arrow area uses the same fill as the field. Its
        // position still comes from the original native button rectangle.
        const int x = (info.rcButton.left + info.rcButton.right) / 2;
        const int y = (info.rcButton.top + info.rcButton.bottom) / 2;
        const int half = wxMin(control.FromDIP(4),
            static_cast<int>((info.rcButton.right - info.rcButton.left - 2) / 2));
        if (half > 1) {
            HPEN pen = ::CreatePen(PS_SOLID, wxMax(1, control.FromDIP(1)), paletteRGB(fg));
            if (pen) {
                HGDIOBJ oldPen = ::SelectObject(dc, pen);
                ::MoveToEx(dc, x - half, y - half / 2, nullptr);
                ::LineTo(dc, x, y + half / 2);
                ::LineTo(dc, x + half, y - half / 2);
                ::SelectObject(dc, oldPen);
                ::DeleteObject(pen);
            }
        }
        ::RestoreDC(dc, saved);
    }
    if (msg != WM_PRINTCLIENT)
        ::ReleaseDC(hwnd, dc);
}
#endif

mmComboBox::mmComboBox(
    wxWindow* parent_win,
    wxWindowID win_id,
    wxSize size,
    long style,
    bool paletteRendering
) :
    mmPaletteCombo<wxComboBox>(paletteRendering),
    m_is_initialized(false)
{
    Create(parent_win, win_id, "", wxDefaultPosition, size, 0, nullptr, style);
    Bind(wxEVT_CHAR_HOOK,           &mmComboBox::onCharHook, this);
    Bind(wxEVT_SET_FOCUS,           &mmComboBox::onSetFocus, this);
    Bind(wxEVT_KILL_FOCUS,          &mmComboBox::onKillFocus, this);
    Bind(wxEVT_COMBOBOX_DROPDOWN,   &mmComboBox::onDropDown, this);
    Bind(wxEVT_TEXT,                &mmComboBox::onTextUpdated, this);
    Bind(wxEVT_KEY_DOWN,            &mmComboBox::onKeyDown, this);
    mmThemeAutoColour(this);
}

bool mmComboBox::mmIsValid() const
{
    return (m_name_id_m.count(GetValue()) == 1);
}

int64 mmComboBox::mmGetId() const
{
    auto text = GetValue();
    if (m_name_id_m.count(text) == 1)
        return m_name_id_m.at(text);
    else
        return -1;
}

void mmComboBox::mmSetId(int64 id)
{
    auto result = std::find_if(m_name_id_m.begin(), m_name_id_m.end(),
        [id](const std::pair<wxString, int64>& name_id) {
            return name_id.second == id;
        }
    );

    if (result != m_name_id_m.end())
        ChangeValue(result->first);
}

const wxString mmComboBox::mmGetPattern() const
{
    auto value = GetValue();
    if (m_name_id_m.find(value) == m_name_id_m.end())
        return value;

    wxString buffer;
    for (const wxString& c : value) {
        if (wxString(R"(.^$*+?()[{\|)").Contains(c)) {
            // editor match "}"
            buffer += R"(\)";
        }
        buffer += c;
    }
    return buffer;
}

void mmComboBox::mmDoReInitialize()
{
    Clear();
    init();
    m_is_initialized = false;
    wxFocusEvent evt(wxEVT_SET_FOCUS);
    onSetFocus(evt);
}

void mmComboBox::onSetFocus(wxFocusEvent& event)
{
    initAutocomplete();
    event.Skip();
}

void mmComboBox::onKillFocus(wxFocusEvent& event)
{
    SetInsertionPointEnd();
    event.Skip();
}

void mmComboBox::onDropDown(wxCommandEvent& event)
{
    initAutocomplete();
    event.Skip();
}

void mmComboBox::initAutocomplete()
{
    if (!m_is_initialized) {
        wxArrayString auto_complete;
        for (const auto& item : m_name_id_m) {
            auto_complete.Add(item.first);
        }
        auto_complete.Sort(CaseInsensitiveLocaleCmp);

       this->AutoComplete(auto_complete);
       if (!auto_complete.empty()) {
           wxString selection = GetValue();
           Set(auto_complete);
           ChangeValue(selection);
           if (!selection.IsEmpty() && FindString(selection, false) != wxNOT_FOUND)
               SetStringSelection(selection);
       }
       if (auto_complete.GetCount() == 1) {
           Select(0);
       }
       m_is_initialized = true;
   }
}

void mmComboBox::onTextUpdated(wxCommandEvent& event)
{
    this->SetEvtHandlerEnabled(false);
    const auto& typedText = event.GetString();
#if defined (__WXMAC__)
    // Filtering the combobox as the user types because on Mac autocomplete function doesn't work
    // PLEASE DO NOT REMOVE!!
    if ((m_is_initialized) && (typedText.IsEmpty() || (this->GetSelection() == -1))) {
        this->Clear();

        for (auto& entry : m_name_id_m) {
            if (entry.first.Lower().Matches(typedText.Lower().Prepend("*").Append("*")))
                this->Append(entry.first);
            }

        this->ChangeValue(typedText);
        this->SetInsertionPointEnd();
        if (!typedText.IsEmpty())
            this->Popup();
        else
            this->Dismiss();
    }
#endif
    for (const auto& item : m_name_id_m) {
        if ((item.first.CmpNoCase(typedText) == 0) && (item.first.Cmp(typedText) != 0)) {
            ChangeValue(item.first);
            SetInsertionPointEnd();
            wxCommandEvent evt(wxEVT_COMBOBOX, this->GetId());
            AddPendingEvent(evt);
            break;
        }
    }
    this->SetEvtHandlerEnabled(true);
    event.Skip();
}

void mmComboBox::onCharHook(wxKeyEvent& event)
{
    switch (event.GetKeyCode()) {
        case WXK_RETURN:
            auto text = GetValue();
            for (const auto& [name, id] : m_name_id_m) {
                if (name.CmpNoCase(text) == 0) {
                    ChangeValue(name);
                    Dismiss();
                    break;
                }
            }
            break;
    }
    event.Skip();
}

void mmComboBox::onKeyDown(wxKeyEvent&  event)
{
    switch (event.GetKeyCode()) {
        case WXK_RETURN:
            if (event.ShiftDown() || GetValue().IsEmpty()) {
                Popup();
            }
            break;
    }
    event.Skip();
}

//----------------------------------------------------------------
mmComboBoxCustom::mmComboBoxCustom(
    wxWindow* parent_win,
    wxArrayString& name_a,
    wxWindowID win_id,
    wxSize size
) :
    mmComboBox(parent_win, win_id, size)
{
    // note: m_name_id_m is a map from name to index (not to data id)
    int i = 0;
    for (const wxString& name : name_a) {
        m_name_id_m[name] = i++;
    }
}

//----------------------------------------------------------------
mmComboBoxCurrency::mmComboBoxCurrency(
    wxWindow* parent_win,
    wxWindowID id,
    wxSize size
) :
    mmComboBox(parent_win, id, size)
{
    init();
    wxArrayString name_a;
    for (const auto& name_id : m_name_id_m) {
        name_a.Add(name_id.first);
    }
    Set(name_a);
}

void mmComboBoxCurrency::init()
{
    m_name_id_m = CurrencyModel::instance().find_all_name_id_m();
}

//----------------------------------------------------------------
// account_id: always include this account (even if it is closed)
// only_open: exclude closed accounts (other than account_id)
mmComboBoxAccount::mmComboBoxAccount(
    wxWindow* parent_win,
    wxWindowID win_id,
    wxSize size,
    int64 account_id,
    bool only_open,
    bool paletteRendering
) :
    mmComboBox(parent_win, win_id, size, 0, paletteRendering),
    m_account_id(account_id),
    m_only_open(only_open)
{
    init();
    wxArrayString name_a;
    for (const auto& name_id : m_name_id_m) {
        name_a.Add(name_id.first);
    }
    Set(name_a);
}

void mmComboBoxAccount::init()
{
    m_name_id_m = AccountModel::instance().find_all_name_id_m(m_only_open);
    if (m_account_id > -1) {
        const wxString account_name = AccountModel::instance().get_id_name(m_account_id);
        m_name_id_m[account_name] = m_account_id;
    }
}

//----------------------------------------------------------------
// cat_id: always include this category (even if it is inactive)
// only_active: exclude inactive categories (other than cat_id)
mmComboBoxCategory::mmComboBoxCategory(
    wxWindow* parent_win,
    wxWindowID win_id,
    wxSize size,
    int64 cat_id,
    bool only_active,
    bool fillComboBox,
    bool paletteRendering
) :
    mmComboBox(parent_win, win_id, size, wxTE_PROCESS_ENTER, paletteRendering),
    m_cat_id(cat_id),
    m_only_active(only_active)
{
    Bind(wxEVT_KEY_DOWN, &mmComboBoxCategory::onCatKeyDown, this);

    if (!fillComboBox)
        return;

    init();
    wxArrayString name_a;
    for (const auto& name_id : m_name_id_m) {
        name_a.Add(name_id.first);
    }
    Set(name_a);
}

void mmComboBoxCategory::init()
{
    m_name_id_m.clear();
    m_fullname_id_m = CategoryModel::instance().find_all_id_mFullname(m_only_active);
    if (m_cat_id > -1) {
        m_fullname_id_m.insert(std::make_pair(
            CategoryModel::instance().get_id_fullname(m_cat_id),
            m_cat_id
        ));
    }

    // note: m_name_id_m is a map from fullname to index (not to cat_id)
    int i = 0;
    for (const auto& fullname_id : m_fullname_id_m) {
        m_name_id_m[fullname_id.first] = i++;
    }
}

int64 mmComboBoxCategory::mmGetCategoryId() const
{
    const wxString text = GetValue();
    if (m_fullname_id_m.count(text) == 1)
        return m_fullname_id_m.at(text);
    else
        return -1;
}

void mmComboBoxCategory::onCatKeyDown(wxKeyEvent& event)
{
    if (event.GetKeyCode() == WXK_RETURN) {
        if (event.AltDown()) {
            openCategoryDialog();
            return;
        }
    }
    else if (event.GetUnicodeKey() == ':') {
        auto text = GetValue();
        const auto delimiter = InfoModel::instance().getString("CATEG_DELIMITER", ":");
        ChangeValue(text.Trim() + delimiter);
        SetInsertionPointEnd();
        return;  // !important: no further processing
    }
    event.Skip();
}

void mmComboBoxCategory::openCategoryDialog()
{
    CategoryManager dlg(this->m_parent, true, mmGetCategoryId(), GetValue());
    dlg.ShowModal();
    if (dlg.getRefreshRequested())
        mmDoReInitialize();
    if (dlg.getCategId() > -1)
        ChangeValue(CategoryModel::instance().get_id_fullname(dlg.getCategId()));
    SelectAll();
}


//----------------------------------------------------------------
// payee_id: always include this payee (even if it is inactive)
// only_active: exclude inactive payees (other than payee_id)
mmComboBoxPayee::mmComboBoxPayee(
    wxWindow* parent_win,
    wxWindowID win_id,
    wxSize size,
    int64 payee_id,
    bool only_active,
    bool paletteRendering
) :
    mmComboBox(parent_win, win_id, size, 0, paletteRendering),
    m_payee_id(payee_id),
    m_only_active(only_active)
{
    Bind(wxEVT_KEY_DOWN, &mmComboBoxPayee::onPayKeyDown, this);
    init();
    wxArrayString name_a;
    for (const auto& name_id : m_name_id_m) {
        name_a.Add(name_id.first);
    }
    Set(name_a);
}

//----------------------------------------------------------------
void mmComboBoxPayee::init()
{
    m_name_id_m = PayeeModel::instance().find_all_name_id_m(m_only_active);
    if (m_payee_id > -1) {
        const wxString payee_name = PayeeModel::instance().get_id_name(m_payee_id);
        m_name_id_m[payee_name] = m_payee_id;
    }
}

void mmComboBoxPayee::onPayKeyDown(wxKeyEvent& event)
{
    if (event.GetKeyCode() == WXK_RETURN && event.AltDown()) {
        mmPayeeDialog dlg(this->m_parent, true, "mmPayeeDialog", GetValue());
        dlg.ShowModal();
        if (dlg.getRefreshRequested())
            mmDoReInitialize();
        const PayeeData* payee_n = PayeeModel::instance().get_idN_data_n(dlg.getPayeeId());
        if (payee_n) {
            SetValue(payee_n->m_name);  // Triggers EVT_TEXT, which allows to update the category
            SetInsertionPointEnd();
        }
    }

    event.Skip();
}

//----------------------------------------------------------------
mmComboBoxUsedPayee::mmComboBoxUsedPayee(
    wxWindow* parent_win,
    wxWindowID win_id,
    wxSize size
) :
    mmComboBox(parent_win, win_id, size)
{
    init();
    wxArrayString name_a;
    for (const auto& name_id : m_name_id_m) {
        name_a.Add(name_id.first);
    }
    Set(name_a);
}

void mmComboBoxUsedPayee::init()
{
    std::set<int64> payee_id_m = PayeeModel::instance().find_used_id_m();
    m_name_id_m.clear();
    for (int64 payee_id : payee_id_m) {
        const wxString payee_name = PayeeModel::instance().get_id_name(payee_id);
        m_name_id_m[payee_name] = payee_id;
    }
}
