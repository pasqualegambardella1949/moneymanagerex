/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../LoanSchedule.h"
#include <iostream>
#include <stdexcept>

using namespace mmex::loan;
namespace
{
unsigned checks=0;
void check(bool ok,const char* message)
{
    if (!ok) throw std::runtime_error(message);
    ++checks;
}
template<class F> void rejects(F call)
{
    try { call(); } catch (const std::invalid_argument&) { ++checks; return; }
    throw std::runtime_error("Expected invalid forecast rejection");
}
void invariant(const RevisedForecast& plan,Money opening)
{
    check(plan.actualPrincipal==opening,"Actual debt is independent of forecast");
    Money balance=opening;
    unsigned previous=0;
    std::string due;
    for (const auto& row:plan.rows)
    {
        const auto& a=row.amounts;
        check(a.number>previous && row.dueDate>due,"Stable ordered occurrences");
        check(a.split.principal>=0 && a.split.interest>=0 && a.payment>0,"Positive projected payment");
        check(a.payment==a.split.principal+a.split.interest,"Payment equals split");
        balance-=a.split.principal;
        check(balance>=0 && a.remainingPrincipal==balance,"Residual never negative");
        previous=a.number; due=row.dueDate;
    }
    check(balance==plan.unallocatedPrincipal,"Unallocated principal explicit");
}
void manualCase()
{
    const std::string base="2026-12-28",first="2027-01-28";
    const auto original=buildLoanPlan(1000000,6,12,base,first);
    const ForecastPayment firstPaid{1,first,original.front().amounts.split};
    std::vector<ForecastPayment> events{firstPaid};
    auto plan=reviseLoanPlan(1000000,6,12,base,first,{},events);
    invariant(plan,918934);
    check(plan.rows.size()==11 && plan.rows.front().amounts.number==2,"Original occurrence identifiers preserved");
    check(plan.rows.front().amounts.payment==original[1].amounts.payment &&
        plan.rows.back().amounts.payment==original.back().amounts.payment,"Matching actual payment retains original rounding");
    events.push_back({0,"2027-02-15",{100000,0}});
    auto lower=reviseLoanPlan(1000000,6,12,base,first,{},events);
    auto shorter=reviseLoanPlan(1000000,6,12,base,first,{},events,ForecastPolicy::KeepPayment);
    invariant(lower,818934); invariant(shorter,818934);
    check(lower.unallocatedPrincipal==0 && shorter.unallocatedPrincipal==0,"Full principal forecast");
    check(lower.rows.size()==11 && lower.rows.back().dueDate==original.back().dueDate,"Same maturity");
    check(lower.rows.front().amounts.payment<original[1].amounts.payment,"Reduced installment");
    check(shorter.rows.front().amounts.payment==original[1].amounts.payment &&
        shorter.rows.size()<lower.rows.size(),"Shorter term with same ordinary payment");
    const auto changed=editForecast(lower,2,{70000,2000},true,6,{},ForecastPolicy::KeepEndDate);
    invariant(changed,818934);
    check(changed.rows.front().amounts.payment==72000 && changed.unallocatedPrincipal==0,"Manual edit with reflow");
    auto split=lower.rows.front().amounts.split;
    split.principal-=100;
    auto independent=editForecast(lower,2,split,false,6,{},ForecastPolicy::KeepEndDate);
    invariant(independent,818934);
    check(independent.unallocatedPrincipal==100,"Unallocated tail shown after independent edit");
    check(independent.rows[1].amounts.payment==lower.rows[1].amounts.payment,"Independent edit preserves following amounts");
    rejects([&]{editForecast(lower,1,{100,100},true,6,{},ForecastPolicy::KeepEndDate);});
    rejects([&]{editForecast(lower,2,{818935,0},true,6,{},ForecastPolicy::KeepEndDate);});
    rejects([&]{editForecast(lower,2,{818934,0},false,6,{},ForecastPolicy::KeepEndDate);});
    const auto last=editForecast(lower,2,{818934,0},true,6,{},ForecastPolicy::KeepEndDate);
    check(last.rows.size()==1 && last.unallocatedPrincipal==0,"Manual planned full repayment");
    // Real full repayment remains separate from the planned one.
    events.push_back({0,"2027-02-20",{818934,0}});
    auto paid=reviseLoanPlan(1000000,6,12,base,first,{},events);
    invariant(paid,0); check(paid.rows.empty(),"Actual payoff removes all future rows");
    events.back().voided=true;
    auto reopened=reviseLoanPlan(1000000,6,12,base,first,{},events);
    invariant(reopened,818934); check(reopened.rows.size()==lower.rows.size(),"Voiding payoff restores future plan");
    events.back().voided=false;
    check(reviseLoanPlan(1000000,6,12,base,first,{},events).rows.empty(),"Restored payoff closes forecast again");
    events[1].voided=true; events[2].voided=true;
    check(reviseLoanPlan(1000000,6,12,base,first,{},events).rows.front().amounts.payment==original[1].amounts.payment,"Void extras restores exact original remaining amounts");
    events.push_back(firstPaid);
    rejects([&]{reviseLoanPlan(1000000,6,12,base,first,{},events);});
    check(original.size()==12 && original.front().amounts.payment==86066,"Original contract unchanged");
}
void dayCount()
{
    PaymentSchedule rule; rule.kind=ScheduleKind::CustomDates; rule.interestBasis=InterestBasis::Actual365;
    rule.customDates="2027-01-31 2027-02-15 2027-04-01";
    const std::string base="2027-01-01",first="2027-01-31";
    auto original=buildLoanPlan(1000000,6,3,base,first,rule);
    auto p=reviseLoanPlan(1000000,6,3,base,first,rule,{{0,"2027-01-16",{100000,0}}});
    invariant(p,900000);
    // Interest for 15 days on 10,000 EUR plus 15 days on 9,000 EUR.
    check(p.rows.front().amounts.split.interest==4685,"Actual/365 accrued interest retained after midperiod principal-only repayment");
    auto matching=reviseLoanPlan(1000000,6,3,base,first,rule,{{1,first,original[0].amounts.split}});
    check(matching.rows.front().amounts.payment==original[1].amounts.payment,"Exact Actual/365 prefix preserved");
    auto late=reviseLoanPlan(1000000,6,3,base,first,rule,{{0,"2027-02-01",{100000,0}}});
    invariant(late,900000);check(late.overdueDates && late.rows.front().dueDate==first,"Overdue date remains visible");
    check(late.rows.front().amounts.split.interest==5096,"No negative days in overdue forecast");
    auto extraInterest=reviseLoanPlan(1000000,6,3,base,first,rule,{{0,"2027-01-16",{0,2466}}});
    check(extraInterest.rows.front().amounts.split.interest==2466,"Paid interest not counted again");
    rejects([&]{reviseLoanPlan(1000000,6,3,base,first,rule,{{0,"2026-12-31",{100,0}}});});
}
void maturity()
{
    auto p=reviseLoanPlan(100000,0,1,"2027-01-01","2027-02-01",{},{{1,"2027-02-01",{90000,0}}});
    invariant(p,10000);check(p.rows.empty() && p.unallocatedPrincipal==10000,"Outstanding after final underpayment explicitly visible");
    p=reviseLoanPlan(100000,0,1,"2027-01-01","2027-02-01",{},{{1,"2027-02-01",{90000,0},true}});
    invariant(p,100000);check(p.rows.size()==1 && p.rows[0].amounts.number==1,"Voided occurrence preserved for restore");
    p=reviseLoanPlan(100000,0,12,"2027-01-01","2027-02-01",{},{{0,"2027-01-15",{99999,0}}});
    invariant(p,1);check(p.rows.size()==1 && p.rows[0].amounts.payment==1,"Minor unit payoff has no zero rows");
}
void allSchedules()
{
    for (const auto kind:{ScheduleKind::FixedMonthDay,ScheduleKind::EveryDays,ScheduleKind::EveryWeeks,
        ScheduleKind::MonthWeekday,ScheduleKind::FirstBusinessDay,ScheduleKind::LastBusinessDay,
        ScheduleKind::CustomDates,ScheduleKind::EndOfMonth})
    {
        PaymentSchedule r; r.kind=kind;
        std::string first="2027-02-01";
        if (kind==ScheduleKind::EveryDays) { r.interval=30; r.interestBasis=InterestBasis::Actual365; }
        if (kind==ScheduleKind::CustomDates) {r.interestBasis=InterestBasis::Actual365; r.customDates="2027-02-01 2027-03-15 2027-05-01";}
        if (kind==ScheduleKind::LastBusinessDay || kind==ScheduleKind::EndOfMonth) first=kind==ScheduleKind::EndOfMonth?"2027-02-28":"2027-02-26";
        const auto original=buildLoanPlan(1000000,6,3,"2027-01-01",first,r);
        for (auto policy:{ForecastPolicy::KeepEndDate,ForecastPolicy::KeepPayment})
        {
            auto revised=reviseLoanPlan(1000000,6,3,"2027-01-01",first,r,{{0,"2027-01-15",{100000,0}}},policy);
            invariant(revised,900000);
            check(revised.unallocatedPrincipal==0,"All supported schedule kinds reconcile");
            for (const auto& row:revised.rows)
                check(row.dueDate==original[row.amounts.number-1].dueDate,"Recalculation retains original calendar anchors");
        }
    }
}
}
int main()
{
    try { manualCase(); dayCount(); maturity(); allSchedules(); std::cout << "PASS: " << checks << " forecast checks\n"; return 0; }
    catch(const std::exception& e){ std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
