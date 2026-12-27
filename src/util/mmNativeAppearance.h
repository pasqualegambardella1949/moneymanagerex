#pragma once

// wxWidgets already draws dark-mode menu bars and static-box borders. Its
// supported palette settings can recolour them without subclassing any more
// windows, changing OS colours, or painting over the native scroll loop.
#include "mmComboBoxPalette.h"
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0) && (!defined(wxUSE_DARK_MODE) || wxUSE_DARK_MODE)
#include <wx/msw/darkmode.h>
#include <wx/msw/wrapwin.h>
#include <wx/pen.h>
#include <memory>
#include <utility>

class mmNativeAppearanceSettings final : public wxDarkModeSettings
{
public:
    mmNativeAppearanceSettings() { s_current = this; }
    ~mmNativeAppearanceSettings() override {
        if (s_current == this)
            s_current = nullptr;
    }

    // The full theme is loaded only after native appearance initialization.
    // Cache its validated palette here; colour queries must not re-enter
    // mmImage's metadata mapping, which itself can query system colours.
    static void RefreshThemePalette(bool optedIn)
    {
        if (!s_current)
            return;
        s_current->m_palette.reset();
        if (!optedIn)
            return;
        auto palette = std::make_unique<mmComboBoxPalette>(true, false, true);
        if (palette->UsesSelectionPalette())
            s_current->m_palette = std::move(palette);
    }

    wxColour GetColour(wxSystemColour index) override
    {
        if (const auto* p = ActivePalette()) {
            switch (index) {
                case wxSYS_COLOUR_HIGHLIGHT:
                case wxSYS_COLOUR_MENUHILIGHT:
                    return p->PaletteSelectionColour();
                case wxSYS_COLOUR_HIGHLIGHTTEXT:
                case wxSYS_COLOUR_LISTBOXHIGHLIGHTTEXT:
                    return p->PaletteTextColour();
                // This covers widgets that consult wx's dark-mode colours.
                // OS-owned scrollbars can still choose their native colour.
                case wxSYS_COLOUR_SCROLLBAR:
                    return p->PaletteButtonColour();
                default:
                    break;
            }
        }
        return wxDarkModeSettings::GetColour(index);
    }

    wxColour GetMenuColour(wxMenuColour which) override
    {
        if (const auto* p = ActivePalette()) {
            switch (which) {
                case wxMenuColour::StandardFg:
                    return p->PaletteTextColour();
                case wxMenuColour::StandardBg:
                    return p->PaletteFieldColour();
                case wxMenuColour::DisabledFg:
                    return p->PaletteTextColour(false);
                case wxMenuColour::HotBg:
                    return p->PaletteSelectionColour();
            }
        }
        return wxDarkModeSettings::GetMenuColour(which);
    }

    wxPen GetBorderPen() override
    {
        if (const auto* p = ActivePalette())
            return wxPen(p->FrameColour(true, false, true));
        return wxDarkModeSettings::GetBorderPen();
    }

private:
    const mmComboBoxPalette* ActivePalette() const
    {
        if (!m_palette)
            return nullptr;
        HIGHCONTRASTW contrast{};
        contrast.cbSize = sizeof(contrast);
        if (!::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)
            || (contrast.dwFlags & HCF_HIGHCONTRASTON))
            return nullptr;
        return m_palette.get();
    }

    inline static mmNativeAppearanceSettings* s_current = nullptr;
    std::unique_ptr<mmComboBoxPalette> m_palette;
};
#endif
