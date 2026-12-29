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
// The original contract remains immutable. These records are copies of actual
// payment events; installment 0 represents an extra payment.
struct ForecastPayment
{
    unsigned installment;
    std::string date;
    PaymentSplit split;
    bool voided = false;
};
enum class ForecastPolicy { KeepEndDate, KeepPayment };
struct RevisedForecast
{
    Money actualPrincipal = 0;
    // Principal not covered by the future rows, for example after an
    // underpayment at maturity or a manual change without recalculation.
    Money unallocatedPrincipal = 0;
    bool overdueDates = false;
    std::string effectiveBaseDate;
    // All unpaid original occurrences, including any removed by shortening.
    std::vector<ScheduledInstallment> availableSlots;
    // Only future/unpaid projected rows; posted history is not edited here.
    std::vector<ScheduledInstallment> rows;
};
// Forecast only. The supplied original plan and payment events are never changed.
// Actual/365 tracks interest accrued between actual events, net of actual interest
// paid, and uses the latest recorded date as the earliest projection date.
RevisedForecast reviseLoanPlan(Money openingPrincipal, double annualNominalPercent,
    unsigned count, const std::string& baseDate, const std::string& firstDue,
    const PaymentSchedule& rule, const std::vector<ForecastPayment>& payments,
    ForecastPolicy policy = ForecastPolicy::KeepEndDate);
// Edit the specified unpaid occurrence. Reflow recalculates subsequent rows;
// otherwise subsequent amounts remain unchanged and residuals are recomputed.
// Reject an over-allocation rather than silently changing another amount.
RevisedForecast editForecast(const RevisedForecast& plan, unsigned installment,
    PaymentSplit split, bool reflow, double annualNominalPercent,
    const PaymentSchedule& rule, ForecastPolicy policy);
}
