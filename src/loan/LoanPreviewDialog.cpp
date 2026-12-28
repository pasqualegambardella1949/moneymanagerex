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
#include <cmath>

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
wxButton* addButton(wxWindow* parent,wxSizer* row,const wxString& label)
{
    auto* b=new wxButton(parent,wxID_ANY,label);
    row->Add(b,0,wxRIGHT,6);
    return b;
}

class InputForm : public wxDialog
{
public:
    InputForm(wxWindow* parent,const wxString& title)
        : wxDialog(parent,wxID_ANY,title,wxDefaultPosition,wxDefaultSize,
                   wxDEFAULT_DIALOG_STYLE|wxRESIZE_BORDER)
    {
        m_root=new wxBoxSizer(wxVERTICAL);
        m_grid=new wxFlexGridSizer(2,8,12);
        m_grid->AddGrowableCol(1);
        m_root->Add(m_grid,1,wxEXPAND|wxALL,12);
        SetSizer(m_root);
    }
    void label(const wxString& title,wxWindow* control)
    {
        m_grid->Add(new wxStaticText(this,wxID_ANY,title),0,wxALIGN_CENTER_VERTICAL);
        m_grid->Add(control,1,wxEXPAND);
    }
    wxTextCtrl* field(const wxString& title,const wxString& value)
    {
        auto* control=new wxTextCtrl(this,wxID_ANY,value,wxDefaultPosition,wxSize(240,-1));
        label(title,control);
        return control;
    }
    wxChoice* choice(const wxString& title,std::initializer_list<wxString> values)
    {
        auto* control=new wxChoice(this,wxID_ANY);
        for (const auto& v : values) control->Append(v);
        control->SetSelection(0);
        label(title,control);
        return control;
    }
    void finish()
    {
        m_root->Add(CreateSeparatedButtonSizer(wxOK|wxCANCEL),0,wxEXPAND|wxALL,12);
        m_root->Fit(this);
        m_root->SetSizeHints(this);
        CentreOnParent();
    }
private:
    wxBoxSizer* m_root;
    wxFlexGridSizer* m_grid;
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
    wxListCtrl *m_loans=nullptr,*m_schedule=nullptr,*m_history=nullptr,*m_ledger=nullptr;
    wxStaticText *m_summary=nullptr,*m_detail=nullptr;
    wxNotebook* m_tabs=nullptr;
    wxButton *m_post=nullptr,*m_extra=nullptr,*m_edit=nullptr,*m_cancel=nullptr,*m_restore=nullptr;
    std::vector<LoanRecord> m_records;
    std::vector<ScheduledInstallment> m_plan;
    std::vector<PaymentRecord> m_payments;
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
        auto* create=addButton(this,actions,_t("New mortgage or loan"));
        root->Add(actions,0,wxLEFT|wxRIGHT|wxBOTTOM,10);
        m_loans=makeList(this,{{_t("Name"),210},{_t("Funding account"),125},
            {_t("Opening principal"),125},{_t("Actual debt"),125},{_t("Next payment"),125},{_t("Status"),100}});
        m_loans->SetMinSize(wxSize(-1,130));
        root->Add(m_loans,0,wxEXPAND|wxLEFT|wxRIGHT,10);
        m_detail=new wxStaticText(this,wxID_ANY,"");
        root->Add(m_detail,0,wxEXPAND|wxALL,10);
        m_tabs=new wxNotebook(this,wxID_ANY);
        auto* schedulePage=new wxPanel(m_tabs);
        auto* scheduleSizer=new wxBoxSizer(wxVERTICAL);
        scheduleSizer->Add(new wxStaticText(schedulePage,wxID_ANY,
            _t("Original amortization forecast (fixed rate). Actual debt reflects recorded payments; the forecast is not recalculated.")),0,wxALL,6);
        m_schedule=makeList(schedulePage,{{"#",45},{_t("Due date"),105},{_t("Payment"),110},
            {_t("Principal"),110},{_t("Interest"),100},{_t("Projected debt"),130},{_t("Status"),105}});
        scheduleSizer->Add(m_schedule,1,wxEXPAND|wxALL,6);
        auto* scheduleButtons=new wxBoxSizer(wxHORIZONTAL);
        m_post=addButton(schedulePage,scheduleButtons,_t("Record selected payment"));
        m_extra=addButton(schedulePage,scheduleButtons,_t("Extra payment"));
        scheduleSizer->Add(scheduleButtons,0,wxALL,6);
        schedulePage->SetSizer(scheduleSizer);
        m_tabs->AddPage(schedulePage,_t("Amortization"));
        auto* historyPage=new wxPanel(m_tabs);
        auto* historySizer=new wxBoxSizer(wxVERTICAL);
        m_history=makeList(historyPage,{{_t("Payment ID"),90},{_t("Installment"),105},
            {_t("Date"),105},{_t("Principal"),115},{_t("Interest"),110},{_t("Total"),110},{_t("Status"),100}});
        historySizer->Add(m_history,1,wxEXPAND|wxALL,6);
        auto* historyButtons=new wxBoxSizer(wxHORIZONTAL);
        m_edit=addButton(historyPage,historyButtons,_t("Edit payment"));
        m_cancel=addButton(historyPage,historyButtons,_t("Void payment"));
        m_restore=addButton(historyPage,historyButtons,_t("Restore payment"));
        historySizer->Add(historyButtons,0,wxALL,6);
        historyPage->SetSizer(historySizer);
        m_tabs->AddPage(historyPage,_t("Payments"));
        auto* ledgerPage=new wxPanel(m_tabs);
        auto* ledgerSizer=new wxBoxSizer(wxVERTICAL);
        ledgerSizer->Add(new wxStaticText(ledgerPage,wxID_ANY,
            _t("Actual rows in the isolated test ledger. Void rows do not affect balances or expenses.")),0,wxALL,6);
        m_ledger=makeList(ledgerPage,{{"ID",48},{_t("Date"),105},{_t("Type"),105},
            {_t("Account"),165},{_t("Destination / Category"),190},{_t("Amount"),100},{_t("Status"),95}});
        ledgerSizer->Add(m_ledger,1,wxEXPAND|wxALL,6);
        ledgerPage->SetSizer(ledgerSizer);
        m_tabs->AddPage(ledgerPage,_t("Test transactions"));
        root->Add(m_tabs,1,wxEXPAND|wxALL,10);
        root->Add(CreateSeparatedButtonSizer(wxCLOSE),0,wxEXPAND|wxLEFT|wxRIGHT|wxBOTTOM,10);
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
        m_edit->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ edit(); }); });
        m_cancel->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ changeState(false); }); });
        m_restore->Bind(wxEVT_BUTTON,[this](wxCommandEvent&){ run([&]{ changeState(true); }); });
    }

    void newLoan()
    {
        InputForm form(this,_t("New mortgage or loan"));
        auto* name=form.field(_t("Name"),_t("Test mortgage"));
        auto* principal=form.field(_t("Opening / remaining principal (EUR)"),"500.00");
        auto* rate=form.field(_t("Annual nominal rate (%)"),"4");
        auto* installments=new wxSpinCtrl(&form,wxID_ANY);
        installments->SetRange(1,1200); installments->SetValue(1);
        form.label(_t("Installments"),installments);
        // Selection order follows the explicit ScheduleKind enumeration.
        auto* scheduleKind=form.choice(_t("Payment schedule"),{
            _t("Fixed day of month"),_t("Every N days"),_t("Every N weeks"),
            _t("Weekday of month"),_t("First weekday of month (Mon-Fri)"),
            _t("Last weekday of month (Mon-Fri)"),_t("Custom dates"),_t("End of month")});
        auto* interval=new wxSpinCtrl(&form,wxID_ANY);
        interval->SetRange(1,1200); interval->SetValue(1);
        form.label(_t("Interval (months / days / weeks)"),interval);
        auto* monthDay=new wxSpinCtrl(&form,wxID_ANY);
        monthDay->SetRange(0,31); monthDay->SetValue(0);
        form.label(_t("Day of month (0 = first due day)"),monthDay);
        auto* ordinal=form.choice(_t("Occurrence"),{_t("First"),_t("Second"),_t("Third"),_t("Fourth"),_t("Last")});
        auto* weekday=form.choice(_t("Weekday"),{_t("Monday"),_t("Tuesday"),_t("Wednesday"),_t("Thursday"),_t("Friday"),_t("Saturday"),_t("Sunday")});
        auto* basis=form.choice(_t("Interest convention"),{_t("Nominal periodic (regular periods)"),_t("Actual/365 fixed (actual days)")});
        auto* custom=new wxTextCtrl(&form,wxID_ANY,"",wxDefaultPosition,wxSize(300,70),wxTE_MULTILINE);
        form.label(_t("Custom ISO dates (one per line)"),custom);
        auto updateFields=[=]() {
            const int kind=scheduleKind->GetSelection();
            const bool customKind=kind==static_cast<int>(ScheduleKind::CustomDates);
            const bool fixed=kind==static_cast<int>(ScheduleKind::FixedMonthDay);
            const bool ordinalKind=kind==static_cast<int>(ScheduleKind::MonthWeekday);
            const bool daily=kind==static_cast<int>(ScheduleKind::EveryDays);
            interval->Enable(!customKind);
            monthDay->Enable(fixed);
            ordinal->Enable(ordinalKind); weekday->Enable(ordinalKind);
            custom->Enable(customKind);
            if (customKind || daily) basis->SetSelection(static_cast<int>(InterestBasis::Actual365));
            basis->Enable(!customKind && !daily);
        };
        scheduleKind->Bind(wxEVT_CHOICE,[=](wxCommandEvent&){ updateFields(); });
        updateFields();
        const auto today=wxDateTime::Today();
        auto* base=form.field(_t("Balance date (YYYY-MM-DD)"),today.FormatISODate());
        auto* first=form.field(_t("First due date (YYYY-MM-DD)"),(today+wxDateSpan::Months(1)).FormatISODate());
        auto* funding=form.choice(_t("Funding account (fictional)"),{"Pinco","Pallino"});
        form.label(_t("Clearing account"),new wxStaticText(&form,wxID_ANY,_t("Created automatically; zero opening balance")));
        auto* lender=form.choice(_t("Payee (fictional)"),{payee(1),payee(2)});
        auto* principalCat=form.choice(_t("Principal category"),{category(1),category(3)});
        auto* interestCat=form.choice(_t("Interest category"),{category(2),category(4)});
        form.finish();
        while (form.ShowModal()==wxID_OK)
        {
            try {
                LoanRecord loan;
                loan.name=utf8(name->GetValue());
                loan.openingPrincipal=previewParseMoney(utf8(principal->GetValue()));
                wxString value=rate->GetValue(); value.Replace(",",".");
                // ToCDouble parses the normalized decimal point in the C locale.
                if (!value.ToCDouble(&loan.annualNominalPercent) || !std::isfinite(loan.annualNominalPercent))
                    throw std::invalid_argument("Invalid annual nominal rate");
                loan.installmentCount=static_cast<unsigned>(installments->GetValue());
                auto& rule=loan.paymentSchedule;
                rule.kind=static_cast<ScheduleKind>(scheduleKind->GetSelection());
                rule.interval=interval->IsEnabled()?static_cast<unsigned>(interval->GetValue()):1;
                rule.monthDay=monthDay->IsEnabled()?static_cast<unsigned>(monthDay->GetValue()):0;
                rule.ordinal=ordinal->IsEnabled()?static_cast<unsigned>(ordinal->GetSelection()+1):1;
                rule.weekday=weekday->IsEnabled()?static_cast<unsigned>(weekday->GetSelection()+1):1;
                rule.interestBasis=static_cast<InterestBasis>(basis->GetSelection());
                if (custom->IsEnabled()) rule.customDates=utf8(custom->GetValue());
                loan.baseDate=utf8(base->GetValue());
                loan.firstDueDate=utf8(first->GetValue());
                loan.fundingAccountId=funding->GetSelection()+1;
                loan.payeeId=lender->GetSelection()+1;
                loan.principalCategoryId=principalCat->GetSelection()==0?1:3;
                loan.interestCategoryId=interestCat->GetSelection()==0?2:4;
                // Validate full plan date range before committing the new loan.
                const auto schedule=buildLoanPlan(loan);
                wxString preview=_t("First planned installments")+":\n";
                for (std::size_t n=0;n<std::min<std::size_t>(3,schedule.size());++n)
                    preview+=txt(schedule[n].dueDate)+"  "+euro(schedule[n].amounts.payment)+"\n";
                preview+="\n"+_t("Installments")+": "+txt(std::to_string(schedule.size()))+"\n"+
                    _t("Final due date")+": "+txt(schedule.back().dueDate)+"\n"+
                    _t("Interest convention")+": "+basis->GetStringSelection();
                if (wxMessageBox(preview,_t("Confirm payment schedule"),wxYES_NO|wxNO_DEFAULT|wxICON_QUESTION,&form)!=wxYES)
                    continue;
                m_current=m_session->create(loan);
                refresh();
                return;
            } catch (const LoanRollbackError&) { throw; }
            catch (const wxSQLite3Exception& ex) {
                wxMessageBox(ex.GetMessage(),_t("New mortgage or loan"),wxOK|wxICON_ERROR,&form);
            } catch (const std::exception& ex) {
                wxMessageBox(txt(ex.what()),_t("New mortgage or loan"),wxOK|wxICON_ERROR,&form);
            }
        }
    }

    const PaymentRecord* findPayment(unsigned no) const
    {
        const auto it=std::find_if(m_payments.begin(),m_payments.end(),[no](const PaymentRecord& p){
            return p.request.installmentNo && *p.request.installmentNo==static_cast<Id>(no);
        });
        return it==m_payments.end()?nullptr:&*it;
    }
    wxString state(bool voided) const { return voided?_t("Voided"):_t("Posted"); }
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
                const auto plan=buildLoanPlan(l);
                const auto payments=m_session->model().listPayments(l.id);
                Money due=0;
                for (const auto& scheduled : plan)
                {
                    const auto& installment=scheduled.amounts;
                    if (outstanding==0) break;
                    const auto recorded=std::find_if(payments.begin(),payments.end(),[&](const PaymentRecord& p) {
                        return p.request.installmentNo && *p.request.installmentNo==static_cast<Id>(installment.number) && !p.voided;
                    });
                    if (recorded==payments.end()) { due=installment.payment; break; }
                }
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
        m_schedule->DeleteAllItems(); m_history->DeleteAllItems(); m_ledger->DeleteAllItems();
        m_plan.clear(); m_payments.clear();
        if (!m_current)
        {
            m_detail->SetLabel(_t("Create a mortgage or loan to begin."));
            updateButtons(); return;
        }
        const auto loan=m_session->model().getLoan(m_current);
        m_plan=buildLoanPlan(loan);
        m_payments=m_session->model().listPayments(m_current);
        const auto outstanding=m_session->model().outstandingPrincipal(m_current);
        m_detail->SetLabel(_t("Actual debt")+": "+euro(outstanding)+"     "+
            _t("Recorded expenses")+": "+euro(m_session->expenses(m_current))+"     "+
            _t("Clearing balance")+": "+euro(m_session->accountMovement(loan.clearingAccountId))+"\n"+
            bank(loan.fundingAccountId)+" - "+_t("Total account movement (all test loans)")+": "+
            euro(m_session->accountMovement(loan.fundingAccountId))+"     "+_t("Payee")+": "+payee(loan.payeeId));
        for (const auto& scheduled : m_plan)
        {
            const auto& i=scheduled.amounts;
            const auto* p=findPayment(i.number);
            appendRow(m_schedule,{txt(std::to_string(i.number)),txt(scheduled.dueDate),
                euro(i.payment),euro(i.split.principal),euro(i.split.interest),euro(i.remainingPrincipal),
                p?state(p->voided):_t("Planned")});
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
        m_post->Enable(m_current && selected && !findPayment(m_plan[static_cast<std::size_t>(s)].amounts.number));
        m_extra->Enable(m_current!=0);
        const bool hasHistory=h>=0 && static_cast<std::size_t>(h)<m_payments.size();
        const bool voided=hasHistory && m_payments[static_cast<std::size_t>(h)].voided;
        m_edit->Enable(hasHistory && !voided);
        m_cancel->Enable(hasHistory && !voided);
        m_restore->Enable(hasHistory && voided);
    }

    bool paymentDialog(const LoanRecord& l,PaymentRequest& req,Money available,bool editing)
    {
        InputForm form(this,editing?_t("Edit payment"):_t("Record payment"));
        auto* date=form.field(_t("Payment date (YYYY-MM-DD)"),txt(req.date));
        auto* capital=form.field(_t("Principal (EUR)"),amount(req.split.principal));
        auto* interest=form.field(_t("Interest (EUR)"),amount(req.split.interest));
        form.label(_t("Funding account"),new wxStaticText(&form,wxID_ANY,bank(l.fundingAccountId)));
        form.label(_t("Maximum principal"),new wxStaticText(&form,wxID_ANY,euro(available)));
        form.finish();
        while (form.ShowModal()==wxID_OK)
        {
            try {
                req.date=utf8(date->GetValue());
                req.split={previewParseMoney(utf8(capital->GetValue())),previewParseMoney(utf8(interest->GetValue()))};
                const auto plan=planClearingPayment(l.fundingAccountId,l.clearingAccountId,available,req.split);
                wxString message=_t("Total payment")+": "+euro(req.split.principal+req.split.interest)+"\n\n";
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
                message+="\n"+_t("Actual remaining debt")+": "+euro(plan.remainingPrincipal);
                if (wxMessageBox(message,_t("Confirm test transactions"),wxYES_NO|wxNO_DEFAULT|wxICON_QUESTION,&form)==wxYES)
                    return true;
            } catch (const std::exception& ex) {
                wxMessageBox(txt(ex.what()),_t("Payment"),wxOK|wxICON_ERROR,&form);
            }
        }
        return false;
    }

    void post(bool extra)
    {
        const auto loan=m_session->model().getLoan(m_current);
        PaymentRequest req;
        req.date=utf8(wxDateTime::Today().FormatISODate());
        if (!extra)
        {
            const long row=selection(m_schedule);
            if (row<0) return;
            const auto& scheduled=m_plan.at(static_cast<std::size_t>(row));
            const auto& i=scheduled.amounts;
            if (findPayment(i.number)) return;
            req.installmentNo=static_cast<Id>(i.number);
            req.date=scheduled.dueDate;
            req.split=i.split;
        }
        if (!paymentDialog(loan,req,m_session->model().outstandingPrincipal(m_current),false)) return;
        m_session->post(m_current,req);
        refresh(); m_tabs->SetSelection(2);
    }
    void edit()
    {
        const long row=selection(m_history);
        if (row<0) return;
        const auto p=m_payments.at(static_cast<std::size_t>(row));
        auto req=p.request;
        auto loan=m_session->model().getLoan(m_current);
        if (!paymentDialog(loan,req,m_session->model().outstandingPrincipal(m_current)+p.request.split.principal,true)) return;
        m_session->edit(p.id,req.date,req.split);
        refresh(); m_tabs->SetSelection(1);
    }
    void changeState(bool restore)
    {
        const long row=selection(m_history);
        if (row<0) return;
        const auto p=m_payments.at(static_cast<std::size_t>(row));
        if (wxMessageBox(restore?_t("Restore this payment and all linked transactions?"):
                                _t("Void this payment and all linked transactions? You can restore them later."),
                         _t("Confirm"),wxYES_NO|wxNO_DEFAULT|wxICON_QUESTION,this)!=wxYES) return;
        if (restore) m_session->restore(p.id); else m_session->cancel(p.id);
        refresh(); m_tabs->SetSelection(1);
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
