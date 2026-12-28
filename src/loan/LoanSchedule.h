/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "LoanCalculator.h"
#include <string>
#include <vector>

namespace mmex::loan
{
// Explicit values are part of the experimental schema only.
enum class ScheduleKind { FixedMonthDay=0, EveryDays=1, EveryWeeks=2,
    MonthWeekday=3, FirstBusinessDay=4, LastBusinessDay=5, CustomDates=6,
    EndOfMonth=7 };
enum class InterestBasis { NominalPeriodic=0, Actual365=1 };
struct PaymentSchedule
{
    ScheduleKind kind = ScheduleKind::FixedMonthDay;
    unsigned interval = 1; // months, days or weeks, depending on kind
    unsigned monthDay = 0; // 0 = first due date anchor, 1..31 = explicit fixed day
    unsigned ordinal = 1;  // 1..4, 5 = last; for MonthWeekday only
    unsigned weekday = 1;  // 1 = Monday .. 7 = Sunday
    InterestBasis interestBasis = InterestBasis::NominalPeriodic;
    std::string customDates; // whitespace/comma/semicolon separated ISO dates
};
struct ScheduledInstallment
{
    Installment amounts;
    std::string dueDate;
};
// First due date is the anchor AND must match the selected recurrence.
// Business days mean Monday-Friday only, without holiday adjustments.
std::vector<std::string> paymentDates(const std::string& firstDue,
    unsigned installmentCount, const PaymentSchedule& rule);
// Monthly nominal calculations intentionally delegate to the original engine.
// Other regular nominal rates use 12/monthInterval or 52/weekInterval;
// Actual/365 Fixed uses simple nominal interest for each actual date interval.
std::vector<ScheduledInstallment> buildLoanPlan(Money principal, double annualNominalPercent,
    unsigned installmentCount, const std::string& baseDate,
    const std::string& firstDue, const PaymentSchedule& rule = {});
}
