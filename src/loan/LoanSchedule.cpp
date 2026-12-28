/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "LoanSchedule.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace mmex::loan
{
namespace
{
struct Date { int year, month, day; };
int monthLength(int y, int m)
{
    constexpr int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return days[m-1] + (m == 2 && y%4 == 0 && (y%100 != 0 || y%400 == 0));
}
int daysBeforeYear(int y)
{
    const int n = y-1;
    return n*365+n/4-n/100+n/400;
}
int serial(Date d)
{
    int n = daysBeforeYear(d.year)+d.day-1;
    for (int m=1; m<d.month; ++m) n+=monthLength(d.year,m);
    return n;
}
Date parse(const std::string& s)
{
    if (s.size()!=10 || s[4]!='-' || s[7]!='-')
        throw std::invalid_argument("Expected date YYYY-MM-DD");
    for (std::size_t i=0; i<s.size(); ++i)
        if (i!=4 && i!=7 && (s[i]<'0' || s[i]>'9'))
            throw std::invalid_argument("Invalid date digit");
    const Date d{std::stoi(s.substr(0,4)),std::stoi(s.substr(5,2)),std::stoi(s.substr(8,2))};
    if (d.year<1 || d.month<1 || d.month>12 || d.day<1 || d.day>monthLength(d.year,d.month))
        throw std::invalid_argument("Invalid Gregorian date");
    return d;
}
Date fromSerial(std::int64_t n)
{
    if (n<0 || n>=daysBeforeYear(10000))
        throw std::invalid_argument("Schedule date outside years 0001-9999");
    int lo=1, hi=10000;
    while (lo+1<hi)
    {
        const int mid=lo+(hi-lo)/2;
        if (daysBeforeYear(mid)<=n) lo=mid; else hi=mid;
    }
    int day=static_cast<int>(n)-daysBeforeYear(lo)+1, month=1;
    while (day>monthLength(lo,month))
    {
        day-=monthLength(lo,month);
        ++month;
    }
    return {lo,month,day};
}
std::string format(Date d)
{
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << std::setfill('0') << std::setw(4) << d.year << '-' << std::setw(2) << d.month
      << '-' << std::setw(2) << d.day;
    return s.str();
}
int weekday(Date d) { return serial(d)%7+1; } // 0001-01-01 was Monday
bool monthRule(ScheduleKind k)
{
    return k==ScheduleKind::FixedMonthDay || k==ScheduleKind::EndOfMonth ||
        k==ScheduleKind::MonthWeekday || k==ScheduleKind::FirstBusinessDay ||
        k==ScheduleKind::LastBusinessDay;
}
Date monthDate(Date first, unsigned n, const PaymentSchedule& r)
{
    const auto index=static_cast<std::int64_t>(first.year-1)*12+first.month-1+
        static_cast<std::int64_t>(n)*r.interval;
    if (index>=9999LL*12) throw std::invalid_argument("Schedule date outside years 0001-9999");
    Date d{static_cast<int>(index/12)+1, static_cast<int>(index%12)+1,1};
    const int last=monthLength(d.year,d.month);
    switch (r.kind)
    {
    case ScheduleKind::FixedMonthDay: d.day=std::min(r.monthDay?static_cast<int>(r.monthDay):first.day,last); break;
    case ScheduleKind::EndOfMonth: d.day=last; break;
    case ScheduleKind::MonthWeekday:
        if (r.ordinal==5)
        {
            d.day=last;
            d.day-=(weekday(d)-static_cast<int>(r.weekday)+7)%7;
        }
        else d.day=1+(static_cast<int>(r.weekday)-weekday(d)+7)%7+7*(static_cast<int>(r.ordinal)-1);
        break;
    case ScheduleKind::FirstBusinessDay:
        while (weekday(d)>5) ++d.day;
        break;
    case ScheduleKind::LastBusinessDay:
        d.day=last;
        while (weekday(d)>5) --d.day;
        break;
    default: throw std::invalid_argument("Invalid monthly schedule");
    }
    return d;
}
Money roundMoney(long double n)
{
    if (!std::isfinite(n) || n<0 || n>=static_cast<long double>(std::numeric_limits<Money>::max()))
        throw std::overflow_error("Loan amount outside supported range");
    return static_cast<Money>(std::llround(n));
}
Money add(Money a, Money b)
{
    if (a<0 || b<0 || a>std::numeric_limits<Money>::max()-b)
        throw std::overflow_error("Loan payment outside supported range");
    return a+b;
}
}

std::vector<std::string> paymentDates(const std::string& firstDue,
    unsigned count, const PaymentSchedule& r)
{
    if (count<1 || count>1200 || r.interval<1 || r.interval>1200 ||
        r.monthDay>31 || r.ordinal<1 || r.ordinal>5 || r.weekday<1 || r.weekday>7)
        throw std::invalid_argument("Invalid payment schedule parameters");
    const Date first=parse(firstDue);
    std::vector<std::string> dates;
    dates.reserve(count);
    if (r.kind==ScheduleKind::CustomDates)
    {
        if (r.customDates.size()>count*32ULL)
            throw std::invalid_argument("Custom date list too long");
        auto input=r.customDates;
        std::replace(input.begin(),input.end(),',',' ');
        std::replace(input.begin(),input.end(),';',' ');
        std::istringstream s(input);
        s.imbue(std::locale::classic());
        std::string date;
        while (s>>date)
        {
            parse(date);
            if (dates.size()>=count || (!dates.empty() && date<=dates.back()))
                throw std::invalid_argument("Custom dates must be strictly increasing and match Installments");
            dates.push_back(date);
        }
    }
    else
    {
        if (!r.customDates.empty()) throw std::invalid_argument("Custom dates require Custom schedule");
        for (unsigned n=0; n<count; ++n)
        {
            Date d=first;
            if (monthRule(r.kind)) d=monthDate(first,n,r);
            else if (r.kind==ScheduleKind::EveryDays || r.kind==ScheduleKind::EveryWeeks)
                d=fromSerial(serial(first)+static_cast<std::int64_t>(n)*r.interval*
                    (r.kind==ScheduleKind::EveryWeeks?7:1));
            else throw std::invalid_argument("Unsupported schedule kind");
            dates.push_back(format(d));
        }
    }
    if (dates.size()!=count || dates.front()!=firstDue)
        throw std::invalid_argument("First due date must match the schedule and custom dates must match Installments");
    return dates;
}

std::vector<ScheduledInstallment> buildLoanPlan(Money principal, double tan,
    unsigned count, const std::string& baseDate, const std::string& firstDue,
    const PaymentSchedule& rule)
{
    if (principal<=0 || !std::isfinite(tan) || tan<0)
        throw std::invalid_argument("Invalid loan parameters");
    const auto base=serial(parse(baseDate));
    const auto dates=paymentDates(firstDue,count,rule);
    if (serial(parse(firstDue))<base) throw std::invalid_argument("First due date precedes balance date");
    const bool nominal=rule.interestBasis==InterestBasis::NominalPeriodic;
    if (!nominal && rule.interestBasis!=InterestBasis::Actual365)
        throw std::invalid_argument("Unsupported interest convention");
    if (nominal && !monthRule(rule.kind) && rule.kind!=ScheduleKind::EveryWeeks)
        throw std::invalid_argument("Select Actual/365 for day intervals and custom dates");
    std::vector<ScheduledInstallment> plan;
    plan.reserve(count);
    if (nominal && monthRule(rule.kind) && rule.interval==1)
    {
        // Preserve the original monthly payment and rounding, not just the formula.
        const auto amounts=frenchSchedule(principal,tan,count);
        if (amounts.size()!=count)
            throw std::invalid_argument("Loan pays off before requested installment count due to rounding");
        for (std::size_t i=0; i<amounts.size(); ++i) plan.push_back({amounts[i],dates[i]});
        return plan;
    }
    std::vector<long double> rates;
    rates.reserve(count);
    int previous=base;
    const long double annual=static_cast<long double>(tan)/100.0L;
    for (const auto& date:dates)
    {
        const int current=serial(parse(date));
        const auto rate=nominal ? annual*rule.interval/(monthRule(rule.kind)?12.0L:52.0L)
                                : annual*(current-previous)/365.0L;
        if (!std::isfinite(rate) || rate<0) throw std::invalid_argument("Invalid periodic interest rate");
        rates.push_back(rate);
        previous=current;
    }
    // Present value of one unit of payment on each due date. Backward
    // recursion avoids forming an overflowing compound factor.
    long double pv=0;
    for (auto it=rates.rbegin(); it!=rates.rend(); ++it) pv=(1+pv)/(1+*it);
    if (!std::isfinite(pv) || pv<=0) throw std::overflow_error("Unsupported payment factor");
    const Money regular=roundMoney(static_cast<long double>(principal)/pv);
    if (!regular) throw std::invalid_argument("Payment rounds to zero");
    Money balance=principal;
    for (unsigned i=0; i<count; ++i)
    {
        const Money interest=roundMoney(static_cast<long double>(balance)*rates[i]);
        Money capital=balance;
        if (i+1<count)
        {
            if (regular<interest) throw std::invalid_argument("Payment cannot cover interest");
            capital=regular-interest;
            if (capital>=balance) throw std::invalid_argument("Loan pays off before requested installment count due to rounding");
        }
        const Money payment=add(capital,interest);
        if (!payment) throw std::invalid_argument("Installment rounds to zero");
        balance-=capital;
        plan.push_back({{i+1,{capital,interest},payment,balance},dates[i]});
    }
    return plan;
}
}
