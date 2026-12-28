/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../LoanSchedule.h"
#include <iostream>
#include <stdexcept>
#include <limits>

using namespace mmex::loan;
namespace
{
unsigned checks=0;
void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
    ++checks;
}
template<class F> void rejects(F f)
{
    try { f(); } catch (const std::invalid_argument&) { ++checks; return; }
    throw std::runtime_error("Expected invalid schedule rejection");
}
void dates()
{
    PaymentSchedule r;
    check(paymentDates("2027-01-31",3,r)==std::vector<std::string>{"2027-01-31","2027-02-28","2027-03-31"},"Fixed day anchor");
    check(paymentDates("2028-01-31",3,r)==std::vector<std::string>{"2028-01-31","2028-02-29","2028-03-31"},"Leap year");
    check(paymentDates("1900-01-31",2,r).back()=="1900-02-28","Century non-leap");
    check(paymentDates("2000-01-31",2,r).back()=="2000-02-29","Century leap");
    r.monthDay=30;
    check(paymentDates("2027-02-28",3,r).back()=="2027-04-30","Explicit fixed day after short month");
    rejects([&]{paymentDates("2027-03-31",2,r);});
    r.monthDay=0;
    r.kind=ScheduleKind::EndOfMonth;
    check(paymentDates("2027-02-28",3,r).back()=="2027-04-30","End of month from February");
    r.kind=ScheduleKind::EveryDays; r.interval=30;
    check(paymentDates("2027-01-31",3,r)==std::vector<std::string>{"2027-01-31","2027-03-02","2027-04-01"},"30 days not monthly");
    r.kind=ScheduleKind::EveryWeeks; r.interval=2;
    check(paymentDates("2027-01-04",3,r).back()=="2027-02-01","Fortnightly");
    r.kind=ScheduleKind::MonthWeekday; r.interval=1; r.ordinal=1; r.weekday=1;
    check(paymentDates("2027-01-04",3,r)==std::vector<std::string>{"2027-01-04","2027-02-01","2027-03-01"},"First Monday");
    r.ordinal=5; r.weekday=5;
    check(paymentDates("2027-01-29",3,r).back()=="2027-03-26","Last Friday");
    r.ordinal=4; r.weekday=7;
    check(paymentDates("2027-01-24",2,r).back()=="2027-02-28","Fourth Sunday");
    r.kind=ScheduleKind::FirstBusinessDay;
    check(paymentDates("2027-01-01",6,r).back()=="2027-06-01","First weekday");
    check(paymentDates("2027-04-01",2,r).back()=="2027-05-03","Saturday start");
    r.kind=ScheduleKind::LastBusinessDay;
    check(paymentDates("2027-01-29",2,r).back()=="2027-02-26","Weekend month end");
    r.kind=ScheduleKind::FixedMonthDay;
    for (unsigned interval : {2u,3u,4u,6u,12u})
    {
        r.interval=interval;
        check(paymentDates("2027-01-31",2,r).size()==2,"Multi-month count");
    }
    r.interval=3;
    check(paymentDates("2027-01-31",3,r).back()=="2027-07-31","Quarterly");
    r.interval=12;
    check(paymentDates("2028-02-29",5,r).back()=="2032-02-29","Yearly leap anchor");
    r.kind=ScheduleKind::CustomDates; r.interval=1;
    r.customDates="2027-01-01\n2027-01-20, 2027-04-03";
    check(paymentDates("2027-01-01",3,r).back()=="2027-04-03","Custom dates");
    rejects([&]{paymentDates("2027-01-02",3,r);});
    rejects([&]{paymentDates("2027-01-01",2,r);});
    r.customDates="2027-01-01,2027-01-01";
    rejects([&]{paymentDates("2027-01-01",2,r);});
    r.customDates="2027-01-01,2026-01-01";
    rejects([&]{paymentDates("2027-01-01",2,r);});
    r={};
    rejects([&]{paymentDates("2027-02-29",1,r);});
    rejects([&]{paymentDates("2027-01-+1",1,r);});
    rejects([&]{paymentDates("0000-01-01",1,r);});
    rejects([&]{paymentDates("9999-12-31",2,r);});
    rejects([&]{paymentDates("2027-01-01",0,r);});
    rejects([&]{paymentDates("2027-01-01",1201,r);});
    check(paymentDates("2027-01-01",1200,r).back()=="2126-12-01","1200 dates");
    r.interval=0;
    rejects([&]{paymentDates("2027-01-01",1,r);});
    r={}; r.kind=ScheduleKind::MonthWeekday;
    rejects([&]{paymentDates("2027-01-05",2,r);});
}
void invariants(const std::vector<ScheduledInstallment>& p, Money capital,unsigned count)
{
    check(p.size()==count,"Exact total installments");
    Money balance=capital;
    std::string previous;
    for (unsigned i=0;i<count;++i)
    {
        const auto& row=p[i]; const auto& a=row.amounts;
        check(row.dueDate>previous,"Strictly increasing dates");
        check(a.number==i+1,"Stable installment number");
        check(a.split.principal>=0 && a.split.interest>=0 && a.payment>0,"Nonnegative split");
        check(a.payment==a.split.principal+a.split.interest,"Payment equals split");
        balance-=a.split.principal;
        check(balance==a.remainingPrincipal && balance>=0,"Projected balance");
        previous=row.dueDate;
    }
    check(balance==0,"Full principal repaid");
}
void amounts()
{
    auto monthly=buildLoanPlan(1000000,4,60,"2026-12-28","2027-01-28");
    auto old=frenchSchedule(1000000,4,60);
    invariants(monthly,1000000,60);
    for (unsigned i=0;i<60;++i)
    {
        const auto& a=monthly[i].amounts; const auto& b=old[i];
        check(a.payment==b.payment && a.split.principal==b.split.principal && a.split.interest==b.split.interest && a.remainingPrincipal==b.remainingPrincipal,"Build 24 identical amounts");
    }
    check(monthly.front().amounts.payment==18417 && monthly.back().amounts.payment==18385,"Documented 60-payment baseline");
    check(monthly.back().dueDate=="2031-12-28","Documented maturity");
    auto zero=buildLoanPlan(10000,0,3,"2026-12-28","2027-01-28");
    check(zero.back().amounts.payment==3334,"Zero rate last payment");
    PaymentSchedule r; r.interval=3;
    auto quarter=buildLoanPlan(1000000,6,4,"2027-01-01","2027-04-01",r);
    invariants(quarter,1000000,4);
    check(quarter.front().amounts.split.interest==15000,"Quarterly TAN/4");
    check(quarter.front().amounts.payment==259445,"Quarterly annuity");
    r.kind=ScheduleKind::EveryWeeks; r.interval=1;
    auto week=buildLoanPlan(1000000,6,52,"2027-01-01","2027-01-08",r);
    invariants(week,1000000,52);
    check(week.front().amounts.split.interest==1154,"Weekly TAN/52");
    r.interval=2;
    auto fortnight=buildLoanPlan(1000000,6,26,"2027-01-01","2027-01-15",r);
    invariants(fortnight,1000000,26);
    check(fortnight.front().amounts.split.interest==2308,"Fortnightly TAN/26");
    r.kind=ScheduleKind::EveryDays; r.interval=30;
    rejects([&]{buildLoanPlan(1000000,6,12,"2027-01-01","2027-01-31",r);});
    r.interestBasis=InterestBasis::Actual365;
    auto days=buildLoanPlan(1000000,6,12,"2027-01-01","2027-01-31",r);
    invariants(days,1000000,12);
    check(days.front().amounts.split.interest==4932,"Actual/365 first 30 days");
    r.kind=ScheduleKind::CustomDates;
    r.customDates="2027-01-31 2027-02-15 2027-04-01";
    auto custom=buildLoanPlan(1000000,6,3,"2027-01-01","2027-01-31",r);
    invariants(custom,1000000,3);
    check(custom[0].amounts.split.interest==4932 && custom[1].amounts.split.interest==1649,"Actual/365 irregular interest");
    auto noInterest=buildLoanPlan(10000,0,3,"2027-01-01","2027-01-31",r);
    invariants(noInterest,10000,3);
    check(noInterest.back().amounts.payment==3334,"Irregular zero-rate rounding");
    rejects([&]{buildLoanPlan(1000000,6,3,"2027-02-01","2027-01-31",r);});
    rejects([]{buildLoanPlan(2,0,3,"2027-01-01","2027-02-01");});
    rejects([]{buildLoanPlan(1,0,1200,"2027-01-01","2027-02-01");});
    rejects([]{buildLoanPlan(10000,-1,12,"2027-01-01","2027-02-01");});
    rejects([]{buildLoanPlan(10000,std::numeric_limits<double>::quiet_NaN(),12,"2027-01-01","2027-02-01");});
    invariants(buildLoanPlan(100000000,3,1200,"2027-01-01","2027-02-01"),100000000,1200);
}
}
int main()
{
    try { dates(); amounts(); std::cout << "PASS: " << checks << " schedule checks\n"; return 0; }
    catch(const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
