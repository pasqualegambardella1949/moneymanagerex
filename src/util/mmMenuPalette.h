#pragma once

#include <wx/menu.h>
#include "mmComboBoxPalette.h"
#include "mmNativePaletteChrome.h"

// Apply colours before insertion, so wxWidgets itself sets up owner-drawn
// items, shared margins, accelerators, check marks and radio groups. Do not
// replace the HMENU or intercept any menu command. Explicit swatches win.
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0) && wxUSE_OWNER_DRAWN
#include <wx/dc.h>
#include <wx/msw/wrapwin.h>
#include <wx/bmpbndl.h>
#include <map>

// Native menu popups retain their HWND, native menu loop and hit testing.
// Ask DWM for small corners and no frame only on our registered HMENUs.
class mmPalettePopupChrome
{
public:
    static void Add(HMENU menu, COLORREF colour)
    {
        if (!menu)
            return;
        s_menus[menu] = colour;
        if (!s_hook)
            s_hook = ::SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW,
                nullptr, OnPopupShown, ::GetCurrentProcessId(), ::GetCurrentThreadId(),
                WINEVENT_OUTOFCONTEXT);
        if (!s_popupHook)
            s_popupHook = ::SetWinEventHook(EVENT_SYSTEM_MENUPOPUPSTART, EVENT_SYSTEM_MENUPOPUPSTART,
                nullptr, OnPopupShown, ::GetCurrentProcessId(), ::GetCurrentThreadId(),
                WINEVENT_OUTOFCONTEXT);
    }

    static void Remove(HMENU menu)
    {
        if (!menu)
            return;
        s_menus.erase(menu);
        if (s_menus.empty()) {
            if (s_hook) ::UnhookWinEvent(s_hook);
            if (s_popupHook) ::UnhookWinEvent(s_popupHook);
            s_hook = s_popupHook = nullptr;
        }
    }

private:
    static BOOL CALLBACK ThemePopup(HWND hwnd, LPARAM)
    {
        if (!::IsWindowVisible(hwnd))
            return TRUE;
        wchar_t name[32]{};
        if (!::GetClassNameW(hwnd, name, 32) || ::lstrcmpW(name, L"#32768") != 0)
            return TRUE;
        MENUBARINFO info{};
        info.cbSize = sizeof(info);
        if (::GetMenuBarInfo(hwnd, OBJID_CLIENT, 0, &info)) {
            const auto menu = s_menus.find(info.hMenu);
            if (menu != s_menus.end())
                mmNativePalette::ApplyPopupFrame(hwnd, menu->second);
        }
        return TRUE;
    }

    static void CALLBACK OnPopupShown(HWINEVENTHOOK, DWORD event, HWND hwnd,
        LONG object, LONG child, DWORD, DWORD)
    {
        if (event == EVENT_SYSTEM_MENUPOPUPSTART) {
            // The accessibility event may identify the menu owner instead of
            // the popup. Restrict enumeration to this UI thread and still
            // require the popup's exact registered HMENU.
            ::EnumThreadWindows(::GetCurrentThreadId(), ThemePopup, 0);
        } else if (hwnd && (object == OBJID_WINDOW || object == OBJID_CLIENT) && child == CHILDID_SELF) {
            ThemePopup(hwnd, 0);
        }
    }

    inline static thread_local std::map<HMENU, COLORREF> s_menus;
    inline static thread_local HWINEVENTHOOK s_hook = nullptr;
    inline static thread_local HWINEVENTHOOK s_popupHook = nullptr;
};

// Only separators need different drawing. Keep wxWidgets' native measurement
// and actual separator kind (non-selectable, no command ID).
class mmPaletteMenuSeparator : public wxMenuItem
{
public:
    mmPaletteMenuSeparator(wxMenu* menu, const mmComboBoxPalette& palette)
        : wxMenuItem(menu, wxID_SEPARATOR), m_line(palette.FrameColour(true, false, !palette.UsesSelectionPalette()))
    {
        SetBackgroundColour(palette.PaletteFieldColour());
        SetTextColour(palette.PaletteTextColour());
    }

    bool OnDrawItem(wxDC& dc, const wxRect& rect, wxODAction, wxODStatus) override
    {
        if (rect.width <= 0 || rect.height <= 0)
            return true;
        wxDCPenChanger pen(dc, *wxTRANSPARENT_PEN);
        wxDCBrushChanger brush(dc, wxBrush(GetBackgroundColour()));
        dc.DrawRectangle(rect);
        // Keep a subtle single rule, inset from the popup edges.
        const int inset = wxMin(6, rect.width / 4);
        dc.SetPen(wxPen(m_line, 1));
        const int y = rect.y + rect.height / 2;
        dc.DrawLine(rect.x + inset, y, rect.x + rect.width - inset, y);
        return true;
    }

private:
    wxColour m_line;
};

class mmPaletteMenu : public wxMenu
{
public:
    mmPaletteMenu()
    {
        if (!m_palette.UsesComboPalette())
            return;
        // Set only this popup's native client background, not global system
        // colours, the main menu bar, or unrelated native menus.
        const auto menu = reinterpret_cast<HMENU>(GetHMenu());
        MENUINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = MIM_BACKGROUND;
        if (!menu || !::GetMenuInfo(menu, &info))
            return;
        const auto colour = m_palette.PaletteFieldColour();
        m_background = ::CreateSolidBrush(RGB(colour.Red(), colour.Green(), colour.Blue()));
        if (!m_background)
            return;
        m_previousBackground = info.hbrBack;
        info.hbrBack = m_background;
        if (!::SetMenuInfo(menu, &info)) {
            ::DeleteObject(m_background);
            m_background = nullptr;
        } else {
            mmPalettePopupChrome::Add(menu, mmNativePalette::RGBColour(colour));
            m_registeredMenu = menu;
        }
    }

    ~mmPaletteMenu() override
    {
        mmPalettePopupChrome::Remove(m_registeredMenu);
        if (!m_background)
            return;
        // wxMenu destroys its handle in the base destructor (or its parent
        // menu may have destroyed it already). Detach our brush before freeing
        // it, without overwriting a background changed by another owner.
        const auto menu = reinterpret_cast<HMENU>(GetHMenu());
        if (menu && ::IsMenu(menu)) {
            MENUINFO info{};
            info.cbSize = sizeof(info);
            info.fMask = MIM_BACKGROUND;
            if (!::GetMenuInfo(menu, &info))
                return; // Cannot safely release a possibly referenced brush.
            if (info.hbrBack == m_background) {
                info.hbrBack = m_previousBackground;
                if (!::SetMenuInfo(menu, &info))
                    return;
            }
        }
        ::DeleteObject(m_background);
    }

    wxMenuItem* AppendPaletteSeparator()
    {
        if (!m_palette.UsesComboPalette())
            return wxMenu::AppendSeparator();
        return Append(new mmPaletteMenuSeparator(this, m_palette));
    }

protected:
    wxMenuItem* DoAppend(wxMenuItem* item) override
    {
        ApplyPalette(item);
        return wxMenu::DoAppend(item);
    }

    wxMenuItem* DoInsert(size_t pos, wxMenuItem* item) override
    {
        ApplyPalette(item);
        return wxMenu::DoInsert(pos, item);
    }

private:
    void ApplyPalette(wxMenuItem* item)
    {
        if (!item || !m_palette.UsesComboPalette())
            return;
        // A pre-coloured entry may represent a transaction colour, not chrome.
        if (item->GetBackgroundColour().IsOk() || item->GetTextColour().IsOk())
            return;
        item->SetBackgroundColour(m_palette.PaletteFieldColour());
        item->SetTextColour(m_palette.PaletteTextColour());
#ifdef wxHAS_SVG
        // A custom checked bitmap avoids wxWidgets' grey native
        // check background, while keeping the real checked/radio state.
        // Leave application-provided menu icons/swatches untouched.
        if (item->IsCheckable() && !item->GetBitmap(true).IsOk()
            && !item->GetBitmap(false).IsOk()) {
            const wxSize size(14, 14);
            const auto checked = wxBitmapBundle::FromSVG(item->IsRadio()
                ? "<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16' viewBox='0 0 16 16'><circle cx='8' cy='8' r='3.7' fill='white'/></svg>"
                : "<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16' viewBox='0 0 16 16'><path d='M3 8l3.2 3.2L13 4.5' fill='none' stroke='white' stroke-width='2.3' stroke-linecap='round' stroke-linejoin='round'/></svg>",
                size);
            if (checked.IsOk())
                item->SetBitmaps(checked);
        }
#endif
    }

    mmComboBoxPalette m_palette{true, false, true};
    HBRUSH m_background = nullptr;
    HBRUSH m_previousBackground = nullptr;
    HMENU m_registeredMenu = nullptr;
};
#else
using mmPaletteMenu = wxMenu;
#endif

// Explicitly create only the separator as a palette item: don't replace an
// existing wxMenuItem behind the caller's back or alter any command item.
inline wxMenuItem* mmAppendMenuSeparator(wxMenu* menu)
{
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0) && wxUSE_OWNER_DRAWN
    if (auto* paletteMenu = dynamic_cast<mmPaletteMenu*>(menu))
        return paletteMenu->AppendPaletteSeparator();
#endif
    return menu->AppendSeparator();
}

inline wxMenuItem* mmAppendMenuSeparator(wxMenu& menu)
{
    return mmAppendMenuSeparator(&menu);
}
