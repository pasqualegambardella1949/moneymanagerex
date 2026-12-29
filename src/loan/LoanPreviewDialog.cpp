/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "LoanPreviewDialog.h"
#include "LoanPreviewSession.h"
#include "LoanSchemaText.h"
#include "WxLoanDatabase.h"
#include "base/_defs.h"

#include <wx/wx.h>
#include <wx/listctrl.h>
#include <wx/notebook.h>
#include <wx/spinctrl.h>
#include <wx/wxsqlite3.h>
#include <algorithm>
#include <memory>
#include <initializer_list>
#include <wx/datetime.h>
#include <wx/datectrl.h>
#include <wx/scrolwin.h>
#include <wx/choicdlg.h>
#include <wx/checkbox.h>
#include <map>
#include <cmath>
#include <limits>

namespace mmex::loan
{
namespace
{
wxString txt(const std::string& value) { return wxString::FromUTF8(value.data(),value.size()); }
std::string utf8(const wxString& value)
{
    const auto bytes=value.ToUTF8();
    return bytes.data()?std::string(bytes.data(),bytes.length()):std::string{};
}
wxString amount(Money value) { return txt(previewFormatMoney(value)); }
wxString euro(Money value) { return amount(value)+" EUR"; }

wxString bank(Id id) { return id==1?"Pinco":"Pallino"; }
wxString technical(const LoanRecord& l) { return _t("Clearing account")+": "+txt(l.name); }
wxString category(Id id)
{
    switch(id)
    {
    case 1: return _t("Loan principal");
    case 2: return _t("Loan interest");
    case 3: return _t("Mortgage principal");
    default: return _t("Mortgage interest");
    }
}
wxString payee(Id id) { return id==1?_t("Bank A"):_t("Bank B"); }

wxListCtrl* makeList(wxWindow* parent,
                     std::initializer_list<std::pair<wxString,int>> columns)
{
    auto* list=new wxListCtrl(parent,wxID_ANY,wxDefaultPosition,wxDefaultSize,
                              wxLC_REPORT|wxLC_SINGLE_SEL);
    int column=0;
    for (const auto& spec : columns)
        list->InsertColumn(column++,spec.first,wxLIST_FORMAT_LEFT,spec.second);
    return list;
}
void appendRow(wxListCtrl* list,std::initializer_list<wxString> data)
{
    auto it=data.begin();
    const long row=list->InsertItem(list->GetItemCount(),*it++);
    int col=1;
    for (;it!=data.end();++it) list->SetItem(row,col++,*it);
}
long selection(wxListCtrl* list)
{
    return list->GetNextItem(-1,wxLIST_NEXT_ALL,wxLIST_STATE_SELECTED);
}
wxButton* helpIcon(wxWindow* parent,const wxString& title,const wxString& help)
{
    auto* info=new wxButton(parent,wxID_ANY,wxString::FromUTF8("\xE2\x93\x98"),
        wxDefaultPosition,wxDefaultSize,wxBU_EXACTFIT);
    info->SetName(_t("Help")+": "+title);
    info->SetToolTip(help);
    info->Bind(wxEVT_BUTTON,[parent,title,help](wxCommandEvent&){
        wxMessageBox(help,title,wxOK|wxICON_INFORMATION,parent);
    });
    return info;
}
wxButton* addButton(wxWindow* parent,wxSizer* row,const wxString& label,const wxString& help)
{
    auto* b=new wxButton(parent,wxID_ANY,label);
    b->SetToolTip(help);
    row->Add(b,0,wxALIGN_CENTER_VERTICAL|wxRIGHT,2);
    row->Add(helpIcon(parent,label,help),0,wxALIGN_CENTER_VERTICAL|wxRIGHT,8);
    return b;
}
wxString basisName(InterestBasis basis)
{
    return basis==InterestBasis::Actual365?_t("Actual/365 fixed (actual days)"):_t("Nominal periodic (regular periods)");
}
wxString scheduleName(ScheduleKind kind)
{
    switch (kind)
    {
    case ScheduleKind::FixedMonthDay: return _t("Fixed day of month");
    case ScheduleKind::EveryDays: return _t("Every N days");
    case ScheduleKind::EveryWeeks: return _t("Every N weeks");
    case ScheduleKind::MonthWeekday: return _t("Weekday of month");
    case ScheduleKind::FirstBusinessDay: return _t("First weekday of month (Mon-Fri)");
    case ScheduleKind::LastBusinessDay: return _t("Last weekday of month (Mon-Fri)");
    case ScheduleKind::CustomDates: return _t("Custom dates");
    case ScheduleKind::EndOfMonth: return _t("End of month");
    }
    return "-";
}
wxString policyName(ForecastPolicy policy)
{
    return policy==ForecastPolicy::KeepPayment?_t("Keep ordinary payment; shorten term"):
        _t("Keep maturity; recalculate payment");
}
std::string dateValue(wxDatePickerCtrl* control)
{
    const auto value=control->GetValue();
    if (!value.IsValid()) throw std::invalid_argument("Select a valid date");
    return utf8(value.FormatISODate());
}
wxDateTime isoDate(const std::string& value)
{
    wxDateTime date;
    if (!date.ParseISODate(txt(value)) || date.FormatISODate()!=txt(value))
        throw std::invalid_argument("Expected a valid Gregorian date");
    return date;
}

class InputForm : public wxDialog
{
public:
    InputForm(wxWindow* parent,const wxString& title)
        : wxDialog(parent,wxID_ANY,title,wxDefaultPosition,wxDefaultSize,
                   wxDEFAULT_DIALOG_STYLE|wxRESIZE_BORDER)
    {
        m_root=new wxBoxSizer(wxVERTICAL);
        m_content=new wxScrolledWindow(this,wxID_ANY,wxDefaultPosition,wxDefaultSize,
            wxVSCROLL|wxHSCROLL|wxTAB_TRAVERSAL);
        m_content->SetScrollRate(8,8);
        m_grid=new wxFlexGridSizer(2,6,12);
        m_grid->AddGrowableCol(1);
        m_content->SetSizer(m_grid);
        m_root->Add(m_content,1,wxEXPAND|wxALL,12);
        SetSizer(m_root);
    }
    wxWindow* content() const { return m_content; }
    void label(const wxString& title,wxWindow* control,const wxString& help)
    {
        auto* labels=new wxBoxSizer(wxHORIZONTAL);
        auto* text=new wxStaticText(m_content,wxID_ANY,title);
        text->SetToolTip(help);
        control->SetToolTip(help);
        labels->Add(text,0,wxALIGN_CENTER_VERTICAL|wxRIGHT,4);
        labels->Add(helpIcon(m_content,title,help),0,wxALIGN_CENTER_VERTICAL);
        m_grid->Add(labels,0,wxALIGN_CENTER_VERTICAL);
        m_grid->Add(control,1,wxEXPAND);
    }
    wxTextCtrl* field(const wxString& title,const wxString& value,const wxString& help)
    {
        auto* control=new wxTextCtrl(m_content,wxID_ANY,value,wxDefaultPosition,wxSize(240,-1));
        label(title,control,help);
        return control;
    }
    wxChoice* choice(const wxString& title,std::initializer_list<wxString> values,const wxString& help)
    {
        auto* control=new wxChoice(m_content,wxID_ANY);
        for (const auto& v : values) control->Append(v);
        control->SetSelection(0);
        label(title,control,help);
        return control;
    }
    wxDatePickerCtrl* date(const wxString& title,const wxDateTime& value,const wxString& help)
    {
        auto* control=new wxDatePickerCtrl(m_content,wxID_ANY,value,wxDefaultPosition,wxDefaultSize,
            wxDP_DROPDOWN|wxDP_SHOWCENTURY);
        label(title,control,help);
        return control;
    }
    void finish()
    {
        const auto min=m_grid->CalcMin();
        const auto screen=wxGetDisplaySize();
        m_content->SetMinSize(wxSize(std::min(min.x+24,std::max(320,screen.x-100)),
            std::min(min.y+12,std::max(180,screen.y-180))));
        m_content->FitInside();
        m_root->Add(CreateSeparatedButtonSizer(wxOK|wxCANCEL),0,wxEXPAND|wxALL,12);
        m_root->Fit(this);
        m_root->SetSizeHints(this);
        CentreOnParent();
    }
private:
    wxBoxSizer* m_root;
    wxFlexGridSizer* m_grid;
    wxScrolledWindow* m_content;
};

class PreviewDialog final : public wxDialog
{
public:
    explicit PreviewDialog(wxWindow* parent)
        : wxDialog(parent,wxID_ANY,_t("Mortgages and Loans (Preview)"),wxDefaultPosition,
                   wxDefaultSize,wxDEFAULT_DIALOG_STYLE|wxRESIZE_BORDER),
          m_adapter(m_db)
    {
        // Never consult MMEX's current database, models or journal.
        m_db.Open(":memory:");
        m_session=std::make_unique<LoanPreviewSession>(m_adapter,previewLoanSchema);
        build();
        refresh();
        CentreOnParent();
    }

private:
    wxSQLite3Database m_db;
    WxLoanDatabase m_adapter;
    std::unique_ptr<LoanPreviewSession> m_session;
    wxListCtrl *m_loans=nullptr,*m_schedule=nullptr,*m_history=nullptr,*m_ledger=nullptr,*m_original=nullptr;
    wxStaticText *m_summary=nullptr,*m_detail=nullptr,*m_forecastInfo=nullptr;
    wxTextCtrl* m_loanDetails=nullptr;
    wxNotebook* m_tabs=nullptr;
    enum Tab { DetailsTab, AmortizationTab, OriginalTab, PaymentsTab, LedgerTab };
    wxButton *m_post=nullptr,*m_extra=nullptr,*m_edit=nullptr,*m_cancel=nullptr,*m_restore=nullptr;
    wxButton *m_payoff=nullptr,*m_editPlan=nullptr,*m_recalc=nullptr,*m_resetPlan=nullptr;
    std::vector<LoanRecord> m_records;
    std::vector<ScheduledInstallment> m_plan; // immutable original occurrence order
    std::vector<PaymentRecord> m_payments;
    RevisedForecast m_forecast;
    // Preview-only presentation state. No production schema or journal writes.
    std::map<Id,ForecastPolicy> m_policies;
    std::map<Id,RevisedForecast> m_manual;
    wxString m_forecastError;
    Id m_current=0;
    bool m_refreshing=false;

    template<class Action> void run(Action action)
    {
        try { action(); }
        catch (const LoanRollbackError& ex) {
            wxMessageBox(txt(ex.what()),_t("Loan preview stopped"),wxOK|wxICON_ERROR,this);
            EndModal(wxID_CANCEL);
        }
        catch (const wxSQLite3Exception& ex) {
            wxMessageBox(ex.GetMessage(),_t("Loan preview"),wxOK|wxICON_ERROR,this);
        }
        catch (const std::exception& ex) {
            wxMessageBox(txt(ex.what()),_t("Loan preview"),wxOK|wxICON_ERROR,this);
        }
    }

    void build()
    {
        auto* root=new wxBoxSizer(wxVERTICAL);
        auto* warning=new wxStaticText(this,wxID_ANY,
            _t("Experimental preview. All accounts and transactions are fictional and in memory. Closing this window discards them. Your MMEX database is not accessed."));
        warning->Wrap(850);
        root->Add(warning,0,wxEXPAND|wxALL,10);
        m_summary=new wxStaticText(this,wxID_ANY,"");
        root->Add(m_summary,0,wxEXPAND|wxLEFT|wxRIGHT|wxBOTTOM,10);
        auto* actions=new wxBoxSizer(wxHORIZONTAL);
        auto* create=addButton(this,actions,_t("New mortgage or loan"),
            _t("Create a fictional loan from its outstanding principal and contractual schedule."));
        root->Add(actions,0,wxLEFT|wxRIGHT|wxBOTTOM,10);
        m_loans=makeList(this,{{_t("Name"),210},{_t("Funding account"),125},
            {_t("Opening principal"),125},{_t("Actual debt"),125},{_t("Next payment"),125},{_t("Status"),100}});
        m_loans->SetToolTip(_t("Opening principal is the balance at setup; actual debt changes only with posted principal. Next payment is the revised forecast."));
        m_loans->SetMinSize(wxSize(-1,115));
        root->Add(m_loans,0,wxEXPAND|wxLEFT|wxRIGHT,10);
        m_detail=new wxStaticText(this,wxID_ANY,"");
        root->Add(m_detail,0,wxEXPAND|wxALL,10);
        m_tabs=new wxNotebook(this,wxID_ANY);
        auto* detailPage=new wxPanel(m_tabs);
        auto* detailSizer=new wxBoxSizer(wxVERTICAL);
        auto* detailHelp=new wxBoxSizer(wxHORIZONTAL);
        detailHelp->Add(new wxStaticText(detailPage,wxID_ANY,_t("Contract and actual / forecast balances")),0,wxALIGN_CENTER_VERTICAL|wxRIGHT,5);
        detailHelp->Add(helpIcon(detailPage,_t("Loan details"),_t("Original loan parameters are read-only. Actual debt and expenses come from posted transactions; future totals come from the revised forecast.")),0);
        detailSizer->Add(detailHelp,0,wxALL,6);
        m_loanDetails=new wxTextCtrl(detailPage,wxID_ANY,"",wxDefaultPosition,wxDefaultSize,wxTE_MULTILINE|wxTE_READONLY);
        m_loanDetails->SetToolTip(_t("Read-only details of the selected loan."));
        detailSizer->Add(m_loanDetails,1,wxEXPAND|wxALL,6);
        detailPage->SetSizer(detailSizer);
        m_tabs->AddPage(detailPage,_t("Loan details"));
        auto* schedulePage=new wxPanel(m_tabs);
        auto* scheduleSizer=new wxBoxSizer(wxVERTICAL);
        auto* forecastHelp=new wxBoxSizer(wxHORIZONTAL);
        forecastHelp->Add(helpIcon(schedulePage,_t("Amortization columns"),
            _t("Due date is the original occurrence date. Posted rows show actual amounts (payment date in Payments). Planned rows show revised amounts and projected debt. Cancelled forecast rows are not payable. Voided payments can only be restored from Payments.")),0,wxALIGN_TOP|wxRIGHT,4);
        m_forecastInfo=new wxStaticText(schedulePage,wxID_ANY,"");
        forecastHelp->Add(m_forecastInfo,1,wxALIGN_CENTER_VERTICAL);
        scheduleSizer->Add(forecastHelp,0,wxEXPAND|wxALL,6);
        m_schedule=makeList(schedulePage,{{"#",45},{_t("Due date"),105},{_t("Payment"),110},
            {_t("Principal"),110},{_t("Interest"),100},{_t("Projected debt"),130},{_t("Status"),105}});
        m_schedule->SetToolTip(_t("Select a planned row to record or edit its forecast. Posted and voided occurrences cannot be recorded twice."));
        scheduleSizer->Add(m_schedule,1,wxEXPAND|wxALL,6);
        auto* scheduleButtons=new wxBoxSizer(wxHORIZONTAL);
        m_post=addButton(schedulePage,scheduleButtons,_t("Record selected payment"),_t("Record the actual principal and interest for this unpaid occurrence after confirmation."));
        m_extra=addButton(schedulePage,scheduleButtons,_t("Extra payment"),_t("Record an additional actual payment outside the original scheduled occurrences."));
        m_payoff=addButton(schedulePage,scheduleButtons,_t("Pay off principal"),_t("Record all outstanding principal and any final interest charged by the lender. All future principal installments are removed after confirmation."));
        scheduleSizer->Add(scheduleButtons,0,wxALL,4);
        auto* forecastButtons=new wxBoxSizer(wxHORIZONTAL);
        m_editPlan=addButton(schedulePage,forecastButtons,_t("Edit forecast"),_t("Change only the projected split, payment or residual; optionally recalculate subsequent forecast rows. No journal entry is made."));
        m_recalc=addButton(schedulePage,forecastButtons,_t("Recalculate forecast"),_t("Rebuild unpaid amounts from actual debt, keeping maturity or the ordinary payment. Discards manual forecast edits after confirmation."));
        m_resetPlan=addButton(schedulePage,forecastButtons,_t("Restore original plan"),_t("Remove manual revisions, reset the forecast policy, and display the unchanged original contract. Actual posted payments and debt are never reset."));
        scheduleSizer->Add(forecastButtons,0,wxALL,4);
        schedulePage->SetSizer(scheduleSizer);
        m_tabs->AddPage(schedulePage,_t("Amortization"));
        auto* originalPage=new wxPanel(m_tabs);
        auto* originalSizer=new wxBoxSizer(wxVERTICAL);
        auto* originalHelp=new wxBoxSizer(wxHORIZONTAL);
        originalHelp->Add(new wxStaticText(originalPage,wxID_ANY,_t("Original contractual forecast (read-only; independent of actual payments).")),0,wxALIGN_CENTER_VERTICAL|wxRIGHT,4);
        originalHelp->Add(helpIcon(originalPage,_t("Original plan"),_t("The original plan is generated from the unchanged opening balance, rate, dates and installment count. It is not used to post obsolete future amounts.")),0);
        originalSizer->Add(originalHelp,0,wxALL,6);
        m_original=makeList(originalPage,{{"#",45},{_t("Due date"),105},{_t("Payment"),110},
            {_t("Principal"),110},{_t("Interest"),100},{_t("Projected debt"),130}});
        m_original->SetToolTip(_t("Unchanged original schedule, including dates and all amounts."));
        originalSizer->Add(m_original,1,wxEXPAND|wxALL,6);
        originalPage->SetSizer(originalSizer);
        m_tabs->AddPage(originalPage,_t("Original plan"));
        auto* historyPage=new wxPanel(m_tabs);
        auto* historySizer=new wxBoxSizer(wxVERTICAL);
        m_history=makeList(historyPage,{{_t("Payment ID"),90},{_t("Installment"),105},
            {_t("Date"),105},{_t("Principal"),115},{_t("Interest"),110},{_t("Total"),110},{_t("Status"),100}});
        m_history->SetToolTip(_t("Actual payment ID, scheduled occurrence or Extra, actual date, split, total and Posted / Voided state."));
        historySizer->Add(helpIcon(historyPage,_t("Payments columns"),_t("These are actual payment groups, not forecast rows. Voided groups remain in history and have no cash-flow or debt effect.")),0,wxALL,4);
        historySizer->Add(m_history,1,wxEXPAND|wxALL,6);
        auto* historyButtons=new wxBoxSizer(wxHORIZONTAL);
        m_edit=addButton(historyPage,historyButtons,_t("Edit payment"),_t("Change an existing unreconciled payment and update its original transaction IDs. The posting roles cannot change."));
        m_cancel=addButton(historyPage,historyButtons,_t("Void payment"),_t("Reverse the actual debt and cash-flow effects while retaining the payment and its linked transaction IDs."));
        m_restore=addButton(historyPage,historyButtons,_t("Restore payment"),_t("Restore an existing voided payment when its principal still fits the outstanding debt."));
        historySizer->Add(historyButtons,0,wxALL,6);
        historyPage->SetSizer(historySizer);
        m_tabs->AddPage(historyPage,_t("Payments"));
        auto* ledgerPage=new wxPanel(m_tabs);
        auto* ledgerSizer=new wxBoxSizer(wxVERTICAL);
        ledgerSizer->Add(new wxStaticText(ledgerPage,wxID_ANY,
            _t("Actual rows in the isolated test ledger. Void rows do not affect balances or expenses.")),0,wxALL,6);
        m_ledger=makeList(ledgerPage,{{"ID",48},{_t("Date"),105},{_t("Type"),105},
            {_t("Account"),165},{_t("Destination / Category"),190},{_t("Amount"),100},{_t("Status"),95}});
        m_ledger->SetToolTip(_t("Actual transaction ID, date, transfer or withdrawal, account, destination or expense category, amount and state."));
        ledgerSizer->Add(helpIcon(ledgerPage,_t("Test transaction columns"),_t("Principal uses a transfer and a clearing expense; interest uses a bank expense. Voided rows are retained but excluded from balances.")),0,wxALL,4);
        ledgerSizer->Add(m_ledger,1,wxEXPAND|wxALL,6);
        ledgerPage->SetSizer(ledgerSizer);
        m_tabs->AddPage(ledgerPage,_t("Test transactions"));
        root->Add(m_tabs,1,wxEXPAND|wxALL,10);
        root->Add(CreateSeparatedButtonSizer(wxCLOSE),0,wxEXPAND|wxLEFT|wxRIGHT|wxBOTTOM,10);
        if (auto* close=FindWindow(wxID_CLOSE)) close->SetToolTip(_t("Close the preview and discard all temporary test data."));
        Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ EndModal(wxID_CLOSE); },wxID_CLOSE);
        SetSizer(root);
        SetMinSize(wxSize(930,640));
        SetSize(wxSize(1000,700));

        create->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ newLoan(); }); });
        m_loans->Bind(wxEVT_LIST_ITEM_SELECTED,[this](wxListEvent& event){
            if (m_refreshing) return;
            run([&]{
                m_current=m_records.at(static_cast<std::size_t>(event.GetIndex())).id;
                refreshDetails();
            });
        });
        auto update=[this](wxListEvent&){ if (!m_refreshing) updateButtons(); };
        m_schedule->Bind(wxEVT_LIST_ITEM_SELECTED,update);
        m_schedule->Bind(wxEVT_LIST_ITEM_DESELECTED,update);
        m_history->Bind(wxEVT_LIST_ITEM_SELECTED,update);
        m_history->Bind(wxEVT_LIST_ITEM_DESELECTED,update);
        m_post->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ post(false); }); });
        m_extra->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ post(true); }); });
        m_payoff->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ post(true,true); }); });
        m_editPlan->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ editPlan(); }); });
        m_recalc->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ recalculate(); }); });
        m_resetPlan->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ resetPlan(); }); });
        m_edit->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ edit(); }); });
        m_cancel->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ changeState(false); }); });
        m_restore->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ changeState(true); }); });
    }

    void newLoan()
    {
        InputForm form(this,_t("New mortgage or loan"));
        auto* name=form.field(_t("Name"),_t("Test mortgage"),_t("A descriptive name for this financing."));
        auto* principal=form.field(_t("Opening / remaining principal (EUR)"),"500.00",_t("Unpaid principal at the balance date, excluding future interest. Enter a positive amount without thousands separators."));
        auto* rate=form.field(_t("Annual nominal rate (%)"),"4",_t("Fixed annual nominal interest rate (TAN), not APR or the total cost of credit."));
        auto* installments=new wxSpinCtrl(form.content(),wxID_ANY);
        installments->SetRange(1,1200); installments->SetValue(1);
        form.label(_t("Installments"),installments,_t("Number of remaining scheduled payments, not months. Range: 1 to 1200."));
        // Selection order follows the explicit ScheduleKind enumeration.
        auto* scheduleKind=form.choice(_t("Payment schedule"),{
            _t("Fixed day of month"),_t("Every N days"),_t("Every N weeks"),
            _t("Weekday of month"),_t("First weekday of month (Mon-Fri)"),
            _t("Last weekday of month (Mon-Fri)"),_t("Custom dates"),_t("End of month")},
            _t("Calendar recurrence. First due date must match the chosen rule. Weekdays exclude weekends, not public holidays."));
        auto* interval=new wxSpinCtrl(form.content(),wxID_ANY);
        interval->SetRange(1,1200); interval->SetValue(1);
        form.label(_t("Interval (months / days / weeks)"),interval,_t("Distance between payments in the units selected by the schedule. For example, 6 months is semiannual."));
        auto* monthDay=new wxSpinCtrl(form.content(),wxID_ANY);
        monthDay->SetRange(0,31); monthDay->SetValue(0);
        form.label(_t("Day of month (0 = first due day)"),monthDay,_t("Fixed monthly day. Zero uses the first due date as anchor. Short months use their last day."));
        auto* ordinal=form.choice(_t("Occurrence"),{_t("First"),_t("Second"),_t("Third"),_t("Fourth"),_t("Last")},_t("Which occurrence of the chosen weekday is due in each month."));
        auto* weekday=form.choice(_t("Weekday"),{_t("Monday"),_t("Tuesday"),_t("Wednesday"),_t("Thursday"),_t("Friday"),_t("Saturday"),_t("Sunday")},_t("Weekday for the ordinal weekday recurrence."));
        auto* basis=form.choice(_t("Interest convention"),{basisName(InterestBasis::NominalPeriodic),basisName(InterestBasis::Actual365)},_t("Nominal uses regular monthly or weekly periods. Actual/365 uses actual elapsed days; required for day intervals and custom dates."));
        auto* custom=new wxTextCtrl(form.content(),wxID_ANY,"",wxDefaultPosition,wxSize(300,70),wxTE_MULTILINE);
        form.label(_t("Custom ISO dates (one per line)"),custom,_t("Enter exactly the specified number of dates, in increasing order and YYYY-MM-DD format. The first must equal the first due date."));
        auto* customDate=form.date(_t("Custom date to append"),wxDateTime::Today(),_t("Choose a date and append it to the custom date list."));
        auto* appendDate=new wxButton(form.content(),wxID_ANY,_t("Append selected date"));
        form.label(_t("Add custom date"),appendDate,_t("Append the chosen date. You can also edit the text list directly."));
        appendDate->Bind(wxEVT_BUTTON,[=](wxCommandEvent&){
            if (!customDate->GetValue().IsValid()) return;
            const wxString value=custom->GetValue();
            custom->SetValue(value+(value.empty()?wxString():wxString("\n"))+customDate->GetValue().FormatISODate());
        });
        auto preferredBasis=std::make_shared<int>(basis->GetSelection());
        basis->Bind(wxEVT_CHOICE,[basis,preferredBasis](wxCommandEvent&){
            if (basis->IsEnabled()) *preferredBasis=basis->GetSelection();
        });
        auto updateFields=[=]() {
            const int kind=scheduleKind->GetSelection();
            const bool customKind=kind==static_cast<int>(ScheduleKind::CustomDates);
            const bool fixed=kind==static_cast<int>(ScheduleKind::FixedMonthDay);
            const bool ordinalKind=kind==static_cast<int>(ScheduleKind::MonthWeekday);
            const bool daily=kind==static_cast<int>(ScheduleKind::EveryDays);
            interval->Enable(!customKind);
            monthDay->Enable(fixed);
            ordinal->Enable(ordinalKind); weekday->Enable(ordinalKind);
            custom->Enable(customKind); customDate->Enable(customKind); appendDate->Enable(customKind);
            basis->SetSelection(customKind || daily
                ? static_cast<int>(InterestBasis::Actual365) : *preferredBasis);
            basis->Enable(!customKind && !daily);
        };
        scheduleKind->Bind(wxEVT_CHOICE,[=](wxCommandEvent&){ updateFields(); });
        updateFields();
        const auto today=wxDateTime::Today();
        auto* base=form.date(_t("Balance date"),today,_t("Date of the opening unpaid principal. Interest calculations start from this date."));
        auto* first=form.date(_t("First due date"),today+wxDateSpan::Months(1),_t("First forecast installment date. Must be on or after the balance date and match the recurrence."));
        auto* funding=form.choice(_t("Funding account (fictional)"),{"Pinco","Pallino"},_t("Fictional bank account used for the test payment. The real MMEX database is not accessed."));
        form.label(_t("Clearing account"),new wxStaticText(form.content(),wxID_ANY,_t("Created automatically; zero opening balance")),_t("Technical account for the principal transfer and expense. Its net balance is always zero."));
        auto* lender=form.choice(_t("Payee (fictional)"),{payee(1),payee(2)},_t("Fictional lender attached to the principal and interest expenses."));
        auto* principalCat=form.choice(_t("Principal category"),{category(1),category(3)},_t("Expense category for the capital portion, separate from interest."));
        auto* interestCat=form.choice(_t("Interest category"),{category(2),category(4)},_t("Expense category for the interest portion."));
        form.finish();
        LoanRecord loan;
        form.Bind(wxEVT_BUTTON,[&](wxCommandEvent&){
            try {
                loan=LoanRecord{};
                loan.name=utf8(name->GetValue());
                if (std::any_of(m_records.begin(),m_records.end(),[&](const auto& existing){return existing.name==loan.name;}))
                {
                    name->SetFocus();
                    throw std::invalid_argument("A test loan with this name already exists");
                }
                if (loan.name.find_first_not_of(" \t\r\n")==std::string::npos)
                {
                    name->SetFocus();
                    throw std::invalid_argument("Enter a loan name");
                }
                principal->SetFocus();
                loan.openingPrincipal=previewParseMoney(utf8(principal->GetValue()));
                if (loan.openingPrincipal<=0) throw std::invalid_argument("Opening principal must be positive");
                rate->SetFocus();
                wxString value=rate->GetValue(); value.Replace(",",".");
                // ToCDouble parses the normalized decimal point in the C locale.
                if (!value.ToCDouble(&loan.annualNominalPercent) || !std::isfinite(loan.annualNominalPercent) || loan.annualNominalPercent<0)
                    throw std::invalid_argument("Annual nominal rate must be a nonnegative number");
                loan.installmentCount=static_cast<unsigned>(installments->GetValue());
                auto& rule=loan.paymentSchedule;
                rule.kind=static_cast<ScheduleKind>(scheduleKind->GetSelection());
                rule.interval=interval->IsEnabled()?static_cast<unsigned>(interval->GetValue()):1;
                rule.monthDay=monthDay->IsEnabled()?static_cast<unsigned>(monthDay->GetValue()):0;
                rule.ordinal=ordinal->IsEnabled()?static_cast<unsigned>(ordinal->GetSelection()+1):1;
                rule.weekday=weekday->IsEnabled()?static_cast<unsigned>(weekday->GetSelection()+1):1;
                rule.interestBasis=static_cast<InterestBasis>(basis->GetSelection());
                if (custom->IsEnabled()) rule.customDates=utf8(custom->GetValue());
                base->SetFocus(); loan.baseDate=dateValue(base);
                first->SetFocus(); loan.firstDueDate=dateValue(first);
                if (loan.firstDueDate<loan.baseDate)
                    throw std::invalid_argument("First due date must not precede the balance date");
                loan.fundingAccountId=funding->GetSelection()+1;
                loan.payeeId=lender->GetSelection()+1;
                loan.principalCategoryId=principalCat->GetSelection()==0?1:3;
                loan.interestCategoryId=interestCat->GetSelection()==0?2:4;
                // Validate calendar separately so errors focus the relevant field.
                if (custom->IsEnabled()) custom->SetFocus(); else first->SetFocus();
                paymentDates(loan.firstDueDate,loan.installmentCount,rule);
                installments->SetFocus();
                const auto schedule=buildLoanPlan(loan);
                wxString preview=_t("First planned installments")+":\n";
                for (std::size_t n=0;n<std::min<std::size_t>(3,schedule.size());++n)
                    preview+=txt(schedule[n].dueDate)+"  "+euro(schedule[n].amounts.payment)+"\n";
                preview+="\n"+_t("Installments")+": "+txt(std::to_string(schedule.size()))+"\n"+
                    _t("Final due date")+": "+txt(schedule.back().dueDate)+"\n"+
                    _t("Interest convention")+": "+basis->GetStringSelection();
                if (wxMessageBox(preview,_t("Confirm payment schedule"),wxYES_NO|wxNO_DEFAULT|wxICON_QUESTION,&form)==wxYES)
                    form.EndModal(wxID_OK);
            } catch (const std::exception& ex) {
                wxMessageBox(txt(ex.what()),_t("New mortgage or loan"),wxOK|wxICON_ERROR,&form);
            }
        },wxID_OK);
        if (form.ShowModal()!=wxID_OK) return;
        // Do not write anything until the form and confirmation are accepted.
        m_current=m_session->create(loan);
        refresh();
        m_tabs->SetSelection(AmortizationTab);
    }

    const PaymentRecord* findPayment(unsigned no) const
    {
        const auto it=std::find_if(m_payments.begin(),m_payments.end(),[no](const PaymentRecord& p){
            return p.request.installmentNo && *p.request.installmentNo==static_cast<Id>(no);
        });
        return it==m_payments.end()?nullptr:&*it;
    }
    wxString state(bool voided) const { return voided?_t("Voided"):_t("Posted"); }
    ForecastPolicy policy(Id id) const
    {
        const auto it=m_policies.find(id);
        return it==m_policies.end()?ForecastPolicy::KeepEndDate:it->second;
    }
    RevisedForecast deriveForecast(const LoanRecord& l,const std::vector<PaymentRecord>& history,
        ForecastPolicy mode) const
    {
        return buildRevisedForecast(l,history,mode);
    }
    RevisedForecast forecastFor(const LoanRecord& l,const std::vector<PaymentRecord>& history,
        Money outstanding,wxString* error=nullptr) const
    {
        try {
            const auto manual=m_manual.find(l.id);
            auto revised=manual==m_manual.end()?deriveForecast(l,history,policy(l.id)):manual->second;
            if (revised.actualPrincipal!=outstanding)
                throw std::runtime_error("Forecast balance differs from actual debt");
            return revised;
        } catch (const std::exception& ex) {
            // Accounting remains usable even when a forecast cannot be generated.
            if (error) *error=txt(ex.what());
            RevisedForecast unavailable;
            unavailable.actualPrincipal=outstanding;
            unavailable.unallocatedPrincipal=outstanding;
            return unavailable;
        }
    }
    const ScheduledInstallment* forecastRow(unsigned number) const
    {
        const auto it=std::find_if(m_forecast.rows.begin(),m_forecast.rows.end(),[number](const auto& row){
            return row.amounts.number==number;
        });
        return it==m_forecast.rows.end()?nullptr:&*it;
    }
    void refresh()
    {
        m_refreshing=true;
        try {
            m_records=m_session->model().listLoans();
            m_loans->DeleteAllItems();
            Money debt=0, next=0;
            long focused=-1;
            for (const auto& l : m_records)
            {
                const auto outstanding=m_session->model().outstandingPrincipal(l.id);
                const auto payments=m_session->model().listPayments(l.id);
                const auto forecast=forecastFor(l,payments,outstanding);
                const Money due=forecast.rows.empty()?0:forecast.rows.front().amounts.payment;
                debt+=outstanding; next+=due;
                appendRow(m_loans,{txt(l.name),bank(l.fundingAccountId),euro(l.openingPrincipal),euro(outstanding),
                                  due?euro(due):"-",outstanding?_t("Active"):_t("Paid off")});
                if (l.id==m_current) focused=m_loans->GetItemCount()-1;
            }
            if (focused<0 && !m_records.empty()) { focused=0; m_current=m_records.front().id; }
            if (focused>=0) m_loans->SetItemState(focused,wxLIST_STATE_SELECTED,wxLIST_STATE_SELECTED);
            m_summary->SetLabel(_t("Total actual debt")+": "+euro(debt)+"     "+
                _t("Sum of next forecast payments")+": "+euro(next));
            refreshDetails();
        } catch (...) { m_refreshing=false; throw; }
        m_refreshing=false;
        updateButtons();
    }
    void refreshDetails()
    {
        m_schedule->DeleteAllItems(); m_history->DeleteAllItems(); m_ledger->DeleteAllItems(); m_original->DeleteAllItems();
        m_plan.clear(); m_payments.clear(); m_forecast=RevisedForecast{}; m_forecastError.Clear();
        m_loanDetails->ChangeValue(""); m_forecastInfo->SetLabel("");
        if (!m_current)
        {
            m_detail->SetLabel(_t("Create a mortgage or loan to begin."));
            updateButtons(); return;
        }
        const auto loan=m_session->model().getLoan(m_current);
        m_plan=buildLoanPlan(loan);
        m_payments=m_session->model().listPayments(m_current);
        const auto outstanding=m_session->model().outstandingPrincipal(m_current);
        m_forecast=forecastFor(loan,m_payments,outstanding,&m_forecastError);
        wxString note=_t("Revised forecast; posted amounts are actual. Original plan is read-only.");
        if (m_manual.count(m_current)) note+="  "+_t("Manual revisions active.");
        if (!m_forecastError.empty()) note+="\n"+_t("Forecast unavailable")+": "+m_forecastError;
        if (m_forecast.overdueDates) note+="\n"+_t("Overdue dates retained; Actual/365 interest includes elapsed time to the last actual payment once.");
        if (m_forecast.unallocatedPrincipal>0) note+="\n"+_t("Principal outside forecast")+": "+euro(m_forecast.unallocatedPrincipal);
        if (outstanding==0) note+="\n"+_t("Principal paid off. Verify final lender interest separately.");
        m_forecastInfo->SetLabel(note); m_forecastInfo->Wrap(780);
        showLoanDetails(loan);
        m_detail->SetLabel(_t("Actual debt")+": "+euro(outstanding)+"     "+
            _t("Recorded expenses")+": "+euro(m_session->expenses(m_current))+"     "+
            _t("Clearing balance")+": "+euro(m_session->accountMovement(loan.clearingAccountId))+"\n"+
            bank(loan.fundingAccountId)+" - "+_t("Total account movement (all test loans)")+": "+
            euro(m_session->accountMovement(loan.fundingAccountId))+"     "+_t("Payee")+": "+payee(loan.payeeId));
        for (const auto& scheduled : m_plan)
        {
            const auto& i=scheduled.amounts;
            const auto number=txt(std::to_string(i.number));
            const auto date=txt(scheduled.dueDate);
            appendRow(m_original,{number,date,euro(i.payment),euro(i.split.principal),
                euro(i.split.interest),euro(i.remainingPrincipal)});
            const auto* p=findPayment(i.number);
            const auto* future=forecastRow(i.number);
            if (p && !p->voided)
                appendRow(m_schedule,{number,date,euro(p->request.split.principal+p->request.split.interest),
                    euro(p->request.split.principal),euro(p->request.split.interest),"-",_t("Posted")});
            else if (future)
                appendRow(m_schedule,{number,date,euro(future->amounts.payment),euro(future->amounts.split.principal),
                    euro(future->amounts.split.interest),euro(future->amounts.remainingPrincipal),p?_t("Voided"):_t("Planned")});
            else
                appendRow(m_schedule,{number,date,"-","-","-","-",p?_t("Voided"):
                    (m_forecastError.empty()?_t("Cancelled forecast"):_t("Unavailable"))});
        }
        for (const auto& p : m_payments)
            appendRow(m_history,{txt(std::to_string(p.id)),
                p.request.installmentNo?txt(std::to_string(*p.request.installmentNo)):_t("Extra"),
                txt(p.request.date),euro(p.request.split.principal),euro(p.request.split.interest),
                euro(p.request.split.principal+p.request.split.interest),state(p.voided)});
        for (const auto& r : m_session->ledger(m_current))
        {
            const auto type=std::get<std::string>(r[2]);
            appendRow(m_ledger,{txt(std::to_string(std::get<Id>(r[0]))),txt(std::get<std::string>(r[1])),
                type=="Transfer"?_t("Transfer"):_t("Withdrawal"),txt(std::get<std::string>(r[3])),
                txt(std::get<std::string>(r[4])),euro(std::get<Id>(r[5])),
                state(std::get<std::string>(r[6])=="V")});
        }
        updateButtons();
        Layout();
    }

    void updateButtons()
    {
        const long s=selection(m_schedule), h=selection(m_history);
        const bool selected=s>=0 && static_cast<std::size_t>(s)<m_plan.size();
        const unsigned number=selected?m_plan[static_cast<std::size_t>(s)].amounts.number:0;
        const bool canSelect=m_current && selected && forecastRow(number) && !findPayment(number);
        m_post->Enable(canSelect);
        m_editPlan->Enable(canSelect);
        m_recalc->Enable(m_current!=0);
        m_resetPlan->Enable(m_current!=0);
        m_extra->Enable(m_current!=0);
        m_payoff->Enable(m_current && m_forecast.actualPrincipal>0);
        const bool hasHistory=h>=0 && static_cast<std::size_t>(h)<m_payments.size();
        const bool voided=hasHistory && m_payments[static_cast<std::size_t>(h)].voided;
        m_edit->Enable(hasHistory && !voided);
        m_cancel->Enable(hasHistory && !voided);
        m_restore->Enable(hasHistory && voided);
    }

    void showLoanDetails(const LoanRecord& loan)
    {
        wxString details;
        auto line=[&](const wxString& name,const wxString& value){details+=name+": "+value+"\n";};
        auto number=[](auto value){return txt(std::to_string(value));};
        const auto& rule=loan.paymentSchedule;
        line(_t("Name"),txt(loan.name));
        line(_t("Opening / remaining principal"),euro(loan.openingPrincipal));
        line(_t("Annual nominal rate (%)"),wxString::Format("%.8g",loan.annualNominalPercent));
        line(_t("Installments (original)"),number(loan.installmentCount));
        line(_t("Payment schedule"),scheduleName(rule.kind));
        if (rule.kind!=ScheduleKind::CustomDates) line(_t("Interval (months / days / weeks)"),number(rule.interval));
        if (rule.kind==ScheduleKind::FixedMonthDay) line(_t("Day of month (0 = first due day)"),number(rule.monthDay));
        if (rule.kind==ScheduleKind::MonthWeekday)
        {
            const wxString ordinals[]={_t("First"),_t("Second"),_t("Third"),_t("Fourth"),_t("Last")};
            const wxString weekdays[]={_t("Monday"),_t("Tuesday"),_t("Wednesday"),_t("Thursday"),_t("Friday"),_t("Saturday"),_t("Sunday")};
            line(_t("Occurrence"),ordinals[rule.ordinal-1]); line(_t("Weekday"),weekdays[rule.weekday-1]);
        }
        line(_t("Interest convention"),basisName(rule.interestBasis));
        line(_t("Balance date"),txt(loan.baseDate)); line(_t("First due date"),txt(loan.firstDueDate));
        line(_t("Original final due date"),txt(m_plan.back().dueDate));
        if (rule.kind==ScheduleKind::CustomDates) line(_t("Custom dates"),txt(rule.customDates));
        line(_t("Funding account"),bank(loan.fundingAccountId)); line(_t("Clearing account"),technical(loan));
        line(_t("Payee"),payee(loan.payeeId)); line(_t("Principal category"),category(loan.principalCategoryId));
        line(_t("Interest category"),category(loan.interestCategoryId));
        details+="\n";
        line(_t("Actual debt"),euro(m_forecast.actualPrincipal));
        line(_t("Recorded expenses"),euro(m_session->expenses(loan.id)));
        line(_t("Clearing balance"),euro(m_session->accountMovement(loan.clearingAccountId)));
        line(_t("Forecast policy"),policyName(policy(loan.id)));
        line(_t("Future forecast installments"),number(m_forecast.rows.size()));
        line(_t("Next forecast payment"),m_forecast.rows.empty()?wxString("-"):euro(m_forecast.rows.front().amounts.payment));
        line(_t("Revised final due date"),m_forecast.rows.empty()?wxString("-"):txt(m_forecast.rows.back().dueDate));
        auto totals=[&](const std::vector<ScheduledInstallment>& rows,const wxString& title){
            Money interest=0,total=0; bool fits=true;
            for (const auto& row:rows)
            {
                if (interest>std::numeric_limits<Money>::max()-row.amounts.split.interest ||
                    total>std::numeric_limits<Money>::max()-row.amounts.payment) {fits=false; break;}
                interest+=row.amounts.split.interest; total+=row.amounts.payment;
            }
            line(title+" / "+_t("Interest"),fits?euro(interest):_t("Amount outside supported range"));
            line(title+" / "+_t("Total payments"),fits?euro(total):_t("Amount outside supported range"));
        };
        totals(m_plan,_t("Original forecast")); totals(m_forecast.rows,_t("Future forecast"));
        const auto active=std::count_if(m_payments.begin(),m_payments.end(),[](const auto& p){return !p.voided;});
        line(_t("Posted payment groups"),number(active));
        line(_t("Voided payment groups"),number(m_payments.size()-static_cast<std::size_t>(active)));
        line(_t("Principal outside forecast"),euro(m_forecast.unallocatedPrincipal));
        if (!m_forecastError.empty()) line(_t("Forecast error"),m_forecastError);
        m_loanDetails->ChangeValue(details);
    }
    void recalculate()
    {
        if (!m_current) return;
        wxArrayString choices; choices.Add(policyName(ForecastPolicy::KeepEndDate)); choices.Add(policyName(ForecastPolicy::KeepPayment));
        wxSingleChoiceDialog dialog(this,_t("Recalculate the unpaid forecast from actual debt? Manual forecast edits will be discarded. Actual payments will not change."),_t("Recalculate forecast"),choices);
        dialog.SetSelection(static_cast<int>(policy(m_current)));
        if (dialog.ShowModal()!=wxID_OK) return;
        const auto mode=static_cast<ForecastPolicy>(dialog.GetSelection());
        const auto loan=m_session->model().getLoan(m_current);
        deriveForecast(loan,m_payments,mode); // validate before changing UI state
        m_policies[m_current]=mode; m_manual.erase(m_current);
        refresh(); m_tabs->SetSelection(AmortizationTab);
    }
    void resetPlan()
    {
        if (!m_current) return;
        if (wxMessageBox(_t("Remove manual changes and reset the forecast policy? The original contractual plan will be displayed. The operational forecast remains based on actual debt, and posted payments are not changed."),
            _t("Restore original plan"),wxYES_NO|wxNO_DEFAULT|wxICON_QUESTION,this)!=wxYES) return;
        m_policies.erase(m_current); m_manual.erase(m_current);
        refresh(); m_tabs->SetSelection(OriginalTab);
    }
    void editPlan()
    {
        const long row=selection(m_schedule);
        if (row<0 || static_cast<std::size_t>(row)>=m_plan.size()) return;
        const auto number=m_plan[static_cast<std::size_t>(row)].amounts.number;
        const auto* selected=forecastRow(number);
        if (!selected || findPayment(number)) return;
        const auto current=selected->amounts;
        const Money available=current.split.principal+current.remainingPrincipal;
        const auto loan=m_session->model().getLoan(m_current);
        InputForm form(this,_t("Edit forecast installment"));
        form.label(_t("Due date"),new wxStaticText(form.content(),wxID_ANY,txt(selected->dueDate)),_t("Original occurrence date; the forecast editor does not change calendar dates."));
        form.label(_t("Projected debt before payment"),new wxStaticText(form.content(),wxID_ANY,euro(available)),_t("Projected unpaid principal before this installment; not a new actual transaction."));
        auto* mode=form.choice(_t("Edit by"),{_t("Principal and interest"),_t("Total payment and interest"),_t("Projected remaining debt and interest")},_t("Choose one dependent amount. The other amounts are calculated to preserve the accounting identities."));
        auto* value=form.field(_t("Selected amount (EUR)"),amount(current.split.principal),_t("Principal, total payment or projected remaining principal, as selected above."));
        auto* interest=form.field(_t("Interest (EUR)"),amount(current.split.interest),_t("Projected interest only. This does not change any actual paid interest."));
        auto* reflow=new wxCheckBox(form.content(),wxID_ANY,_t("Recalculate subsequent installments"));
        reflow->SetValue(true);
        form.label(_t("Subsequent forecast"),reflow,_t("If unchecked, following splits remain as entered. Over-allocation is rejected and unallocated residual principal is shown."));
        mode->Bind(wxEVT_CHOICE,[mode,value,current](wxCommandEvent&){
            value->SetValue(amount(mode->GetSelection()==1?current.payment:
                (mode->GetSelection()==2?current.remainingPrincipal:current.split.principal)));
        });
        form.finish();
        RevisedForecast candidate;
        form.Bind(wxEVT_BUTTON,[&](wxCommandEvent&){
            try {
                value->SetFocus(); const Money entered=previewParseMoney(utf8(value->GetValue()));
                interest->SetFocus(); const Money charge=previewParseMoney(utf8(interest->GetValue()));
                Money principal=entered;
                value->SetFocus();
                if (mode->GetSelection()==1)
                {
                    if (entered<charge) throw std::invalid_argument("Payment must cover interest");
                    principal=entered-charge;
                }
                else if (mode->GetSelection()==2)
                {
                    if (entered>available) throw std::invalid_argument("Projected debt cannot increase");
                    principal=available-entered;
                }
                candidate=editForecast(m_forecast,number,{principal,charge},reflow->GetValue(),
                    loan.annualNominalPercent,loan.paymentSchedule,policy(m_current));
                wxString message=_t("Projected payment")+": "+euro(principal+charge)+"\n"+
                    _t("Projected remaining debt")+": "+euro(available-principal)+"\n"+
                    _t("Principal outside forecast")+": "+euro(candidate.unallocatedPrincipal)+"\n\n"+
                    _t("Actual payments and transaction IDs will not change.");
                if (wxMessageBox(message,_t("Confirm forecast change"),wxYES_NO|wxNO_DEFAULT|wxICON_QUESTION,&form)==wxYES)
                    form.EndModal(wxID_OK);
            } catch (const std::exception& ex) {
                wxMessageBox(txt(ex.what()),_t("Edit forecast"),wxOK|wxICON_ERROR,&form);
            }
        },wxID_OK);
        if (form.ShowModal()!=wxID_OK) return;
        m_manual[m_current]=std::move(candidate);
        refresh(); m_tabs->SetSelection(AmortizationTab);
    }

    bool paymentDialog(const LoanRecord& l,PaymentRequest& req,Money available,bool editing,
        ForecastPolicy& selectedPolicy,bool fullPayoff=false)
    {
        InputForm form(this,editing?_t("Edit payment"):(fullPayoff?_t("Pay off principal"):_t("Record payment")));
        auto* date=form.date(_t("Payment date"),isoDate(req.date),_t("Actual date of the lender debit. The balance date is the earliest permitted date."));
        auto* capital=form.field(_t("Principal (EUR)"),amount(req.split.principal),_t("Actual reduction in principal, at most the maximum shown. Use zero for an interest-only payment."));
        auto* interest=form.field(_t("Interest (EUR)"),amount(req.split.interest),_t("Actual interest charged by the lender. Enter zero if none. For payoff, enter any final interest separately from principal."));
        if (fullPayoff) capital->SetEditable(false);
        form.label(_t("Funding account"),new wxStaticText(form.content(),wxID_ANY,bank(l.fundingAccountId)),_t("Fictional bank account debited by the total payment."));
        form.label(_t("Maximum principal"),new wxStaticText(form.content(),wxID_ANY,euro(available)),_t("Available actual unpaid principal, including the old capital when editing."));
        auto* strategy=form.choice(_t("Remaining forecast"),{policyName(ForecastPolicy::KeepEndDate),policyName(ForecastPolicy::KeepPayment)},
            _t("Choose lower or higher installments with the original maturity, or retain the ordinary installment and shorten the term when possible. The final installment adjusts for rounding or residual debt."));
        strategy->SetSelection(static_cast<int>(selectedPolicy));
        form.finish();
        const PaymentSplit previous=req.split;
        form.Bind(wxEVT_BUTTON,[&](wxCommandEvent&){
            try {
                PaymentRequest candidate=req;
                date->SetFocus(); candidate.date=dateValue(date);
                if (candidate.date<l.baseDate)
                    throw std::invalid_argument("Payment precedes loan opening date");
                capital->SetFocus();
                candidate.split.principal=previewParseMoney(utf8(capital->GetValue()));
                if (candidate.split.principal>available)
                    throw std::invalid_argument("Principal exceeds outstanding debt");
                if (fullPayoff && candidate.split.principal!=available)
                    throw std::invalid_argument("Payoff must equal the outstanding principal");
                interest->SetFocus();
                candidate.split.interest=previewParseMoney(utf8(interest->GetValue()));
                if (candidate.split.principal==0 && candidate.split.interest==0)
                {
                    capital->SetFocus();
                    throw std::invalid_argument("Enter a positive principal or interest amount");
                }
                if (editing && ((candidate.split.principal>0)!=(previous.principal>0) ||
                                (candidate.split.interest>0)!=(previous.interest>0)))
                    throw std::invalid_argument("Editing cannot add or remove a posting role; void and restore rules preserve the original transactions");
                const auto plan=planClearingPayment(l.fundingAccountId,l.clearingAccountId,available,candidate.split);
                const auto chosen=static_cast<ForecastPolicy>(strategy->GetSelection());
                wxString message=_t("Total payment")+": "+euro(candidate.split.principal+candidate.split.interest)+"\n\n";
                for (const auto& posting : plan.postings)
                {
                    switch(posting.purpose)
                    {
                    case Posting::Purpose::FundingPrincipal:
                        message+=_t("Transfer")+": "+bank(l.fundingAccountId)+" -> "+technical(l); break;
                    case Posting::Purpose::PrincipalExpense:
                        message+=_t("Withdrawal")+": "+technical(l)+" / "+category(l.principalCategoryId); break;
                    case Posting::Purpose::InterestExpense:
                        message+=_t("Withdrawal")+": "+bank(l.fundingAccountId)+" / "+category(l.interestCategoryId); break;
                    }
                    message+=" : "+euro(posting.amount)+"\n";
                }
                message+="\n"+_t("Actual remaining debt")+": "+euro(plan.remainingPrincipal)+"\n";
                if (plan.remainingPrincipal==0)
                    message+=_t("All future principal installments will be cancelled. Verify final lender interest separately.");
                else
                    message+=_t("Remaining forecast")+": "+policyName(chosen);
                if (m_manual.count(l.id)) message+="\n\n"+_t("This actual payment change will discard manual forecast revisions. The original contract and posted history are retained.");
                if (wxMessageBox(message,_t("Confirm test transactions"),wxYES_NO|wxNO_DEFAULT|wxICON_QUESTION,&form)==wxYES)
                {
                    req=std::move(candidate); selectedPolicy=chosen;
                    form.EndModal(wxID_OK);
                }
            } catch (const std::exception& ex) {
                wxMessageBox(txt(ex.what()),_t("Payment"),wxOK|wxICON_ERROR,&form);
            }
        },wxID_OK);
        return form.ShowModal()==wxID_OK;
    }

    void post(bool extra,bool fullPayoff=false)
    {
        if (!m_current) return;
        const auto loan=m_session->model().getLoan(m_current);
        const Money outstanding=m_session->model().outstandingPrincipal(m_current);
        PaymentRequest req;
        req.date=std::max(loan.baseDate,utf8(wxDateTime::Today().FormatISODate()));
        if (extra)
        {
            // Avoid proposing a date before a payment already recorded, while
            // still permitting a user to enter a valid historical payment.
            for (const auto& p:m_payments) if (!p.voided) req.date=std::max(req.date,p.request.date);
            if (fullPayoff) { if (!outstanding) return; req.split.principal=outstanding; }
        }
        else
        {
            const long row=selection(m_schedule);
            if (row<0 || static_cast<std::size_t>(row)>=m_plan.size()) return;
            const auto number=m_plan[static_cast<std::size_t>(row)].amounts.number;
            const auto* scheduled=forecastRow(number);
            if (!scheduled || findPayment(number)) return;
            req.installmentNo=static_cast<Id>(number);
            req.date=scheduled->dueDate;
            req.split=scheduled->amounts.split;
        }
        auto chosen=policy(m_current);
        if (!paymentDialog(loan,req,outstanding,false,chosen,fullPayoff)) return;
        m_session->post(m_current,req);
        // Clear only AFTER the accounting operation succeeds.
        m_policies[m_current]=chosen; m_manual.erase(m_current);
        refresh(); m_tabs->SetSelection(LedgerTab);
    }
    void edit()
    {
        const long row=selection(m_history);
        if (row<0) return;
        const auto p=m_payments.at(static_cast<std::size_t>(row));
        auto req=p.request;
        auto loan=m_session->model().getLoan(m_current);
        auto chosen=policy(m_current);
        if (!paymentDialog(loan,req,m_session->model().outstandingPrincipal(m_current)+p.request.split.principal,true,chosen)) return;
        m_session->edit(p.id,req.date,req.split);
        m_policies[m_current]=chosen; m_manual.erase(m_current);
        refresh(); m_tabs->SetSelection(PaymentsTab);
    }
    void changeState(bool restore)
    {
        const long row=selection(m_history);
        if (row<0) return;
        const auto p=m_payments.at(static_cast<std::size_t>(row));
        wxString message=restore?_t("Restore this payment and all linked transactions?"):
            _t("Void this payment and all linked transactions? You can restore them later.");
        if (m_manual.count(m_current)) message+="\n\n"+_t("Manual forecast changes will be discarded after the actual operation succeeds.");
        if (wxMessageBox(message,_t("Confirm"),wxYES_NO|wxNO_DEFAULT|wxICON_QUESTION,this)!=wxYES) return;
        if (restore) m_session->restore(p.id); else m_session->cancel(p.id);
        m_manual.erase(m_current);
        refresh(); m_tabs->SetSelection(PaymentsTab);
    }
};
}

void showLoanPreview(wxWindow* parent)
{
    try {
        PreviewDialog dialog(parent);
        dialog.ShowModal();
    } catch (const wxSQLite3Exception& ex) {
        wxMessageBox(ex.GetMessage(),_t("Loan preview"),wxOK|wxICON_ERROR,parent);
    } catch (const std::exception& ex) {
        wxMessageBox(txt(ex.what()),_t("Loan preview"),wxOK|wxICON_ERROR,parent);
    }
}
}
