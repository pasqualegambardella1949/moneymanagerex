// Experimental palette rendering for native combo boxes.
// The native wxChoice/wxComboBox classes still own items, selection, editing,
// events and keyboard handling. Only explicitly opted-in controls use this.
#pragma once

#include <wx/choice.h>
#include <wx/combobox.h>
#include <wx/colour.h>

class mmComboBoxPalette
{
public:
    explicit mmComboBoxPalette(bool requested, bool inputControls = false,
        bool actionControls = false);
    virtual ~mmComboBoxPalette() = default;

    bool UsesComboPalette() const { return m_enabled; }
    void ApplyComboPalette(wxWindow& control) const;
    const wxColour& PaletteFieldColour(bool enabled = true) const { return enabled ? m_field : m_disabled; }
    const wxColour& PaletteTextColour(bool enabled = true) const { return enabled ? m_text : m_disabledText; }
    const wxColour& PalettePopupColour() const { return m_popup; }
    const wxColour& PaletteSelectionColour() const { return m_selected; }
    const wxColour& PaletteInactiveSelectionColour() const { return m_inactiveSelection; }
    const wxColour& PaletteHoverColour() const { return m_hover; }
    bool UsesSelectionPalette() const { return m_enabled && m_explicitSelection; }
    const wxColour& PaletteButtonColour() const { return m_button; }
    wxColour FrameColour(bool enabled, bool focused, bool hot) const;
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
    bool UsesPaletteFrame() const { return m_enabled && m_customFrame; }
    // An explicit, accessible header palette can opt in independently of
    // combobox/action rendering. Themes without it retain their old path.
    bool ResolveListHeaderColours(wxColour& background, wxColour& foreground,
        wxColour& hover, wxColour& separator) const;
    void PaintPaletteFrame(wxWindow& control, bool combo) const;
    void RequestPaletteFrame(wxWindow& control, WXUINT msg) const;
#endif

protected:
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
    WXDWORD PaletteStyle(WXDWORD style) const;
    bool DrawPaletteItem(wxChoice& control, WXDRAWITEMSTRUCT* item) const;
    bool MeasurePaletteItem(wxChoice& control, WXMEASUREITEMSTRUCT* item) const;
    bool HandlePaletteMessage(wxChoice& control, WXUINT msg, WXWPARAM wParam,
        WXLPARAM lParam, WXLRESULT& result) const;
    bool PaintsPaletteButton(WXUINT msg) const;
    bool PaintsPaletteFrame(WXUINT msg) const;
    void PaintPaletteButton(wxChoice& control, WXUINT msg, WXWPARAM wParam) const;
#endif

private:
    bool m_enabled = false;
    bool m_customFrame = false;
    bool m_explicitSelection = false;
    wxColour m_inactiveSelection, m_hover;
    mutable bool m_frameHot = false;
    wxColour m_field, m_text, m_popup, m_selected, m_button, m_border,
        m_disabled, m_disabledText;
};

// Using the native base classes also preserves their distinct event contracts
// (wxEVT_CHOICE versus wxEVT_COMBOBOX), item data and native autocomplete.
template<class Control>
class mmPaletteCombo : public Control, public mmComboBoxPalette
{
public:
    explicit mmPaletteCombo(bool requested)
        : Control(), mmComboBoxPalette(requested) {}

#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 0)
protected:
    WXDWORD MSWGetStyle(long style, WXDWORD* exstyle) const override
    {
        return PaletteStyle(Control::MSWGetStyle(style, exstyle));
    }

    bool MSWOnDraw(WXDRAWITEMSTRUCT* item) override
    {
        return UsesComboPalette() ? DrawPaletteItem(*this, item)
                                  : Control::MSWOnDraw(item);
    }

    bool MSWOnMeasure(WXMEASUREITEMSTRUCT* item) override
    {
        if (UsesComboPalette() && MeasurePaletteItem(*this, item))
            return true;
        return Control::MSWOnMeasure(item);
    }

    WXLRESULT MSWWindowProc(WXUINT msg, WXWPARAM wParam, WXLPARAM lParam) override
    {
        WXLRESULT result = 0;
        if (UsesComboPalette()
            && HandlePaletteMessage(*this, msg, wParam, lParam, result))
            return result;

        // Only paint after native paint messages; other messages can dispatch
        // application events that destroy the control.
        const bool paint = UsesComboPalette() && PaintsPaletteButton(msg);
        const bool frame = UsesPaletteFrame() && (PaintsPaletteFrame(msg));
        if (UsesPaletteFrame())
            RequestPaletteFrame(*this, msg);
        result = Control::MSWWindowProc(msg, wParam, lParam);
        if (paint)
            PaintPaletteButton(*this, msg, wParam);
        if (frame)
            PaintPaletteFrame(*this, true);
        return result;
    }
#endif
};

// Return the existing native wxChoice unchanged unless opted in and supported.
wxChoice* mmCreatePaletteChoice(wxWindow* parent, wxWindowID id);
wxChoice* mmCreatePaletteChoice(wxWindow* parent, wxWindowID id,
    const wxPoint& pos, const wxSize& size, const wxArrayString& choices);
wxComboBox* mmCreatePaletteCombo(wxWindow* parent, wxWindowID id, const wxString& value,
    const wxPoint& pos, const wxSize& size, const wxArrayString& choices);
