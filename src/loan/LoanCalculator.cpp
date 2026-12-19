/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "LoanCalculator.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace mmex::loan
{
namespace
{
Money checkedAdd(Money a, Money b)
{
    if (a < 0 || b < 0 || a > std::numeric_limits<Money>::max() - b)
        throw std::invalid_argument("Invalid or overflowing loan amount");
    return a + b;
}

Money roundAmount(long double value)
{
    // Reject values near the upper boundary as well: on platforms where
    // long double == double, converting INT64_MAX to floating point rounds up.
    if (!std::isfinite(value) || value < 0 ||
        value >= static_cast<long double>(std::numeric_limits<Money>::max()))
        throw std::overflow_error("Loan amount outside supported range");
    return static_cast<Money>(std::llround(value));
}

void validatePayment(Money outstanding, PaymentSplit split)
{
    if (outstanding < 0 || split.principal < 0 || split.interest < 0 ||
        split.principal > outstanding ||
        checkedAdd(split.principal, split.interest) == 0)
        throw std::invalid_argument("Invalid loan payment");
}
}

std::vector<Installment> frenchSchedule(
    Money remainingPrincipal, double annualNominalPercent, unsigned months)
{
    if (remainingPrincipal <= 0 ||
        !std::isfinite(annualNominalPercent) || annualNominalPercent < 0 ||
        months == 0 || months > 1200)
        throw std::invalid_argument("Invalid loan parameters");

    const long double monthlyRate =
        static_cast<long double>(annualNominalPercent) / 1200.0L;
    // expm1/log1p avoid cancellation when the rate is close to zero.
    const long double payment = monthlyRate == 0
        ? static_cast<long double>(remainingPrincipal) / months
        : static_cast<long double>(remainingPrincipal) * monthlyRate /
          (-std::expm1(-static_cast<long double>(months) * std::log1p(monthlyRate)));

    const Money regularPayment = roundAmount(payment);
    if (regularPayment == 0)
        throw std::invalid_argument("Payment rounds to zero");

    std::vector<Installment> schedule;
    schedule.reserve(months);
    Money balance = remainingPrincipal;

    for (unsigned number = 1; number <= months && balance > 0; ++number)
    {
        const Money interest = roundAmount(static_cast<long double>(balance) * monthlyRate);
        Money principal = balance;
        if (number < months)
        {
            if (regularPayment < interest)
                throw std::invalid_argument("Payment cannot cover interest");
            principal = std::min(balance, regularPayment - interest);
        }
        // Zero payment before maturity cannot be posted in MMEX.
        if (checkedAdd(principal, interest) == 0)
            throw std::invalid_argument("Installment rounds to zero");
        balance -= principal;
        schedule.push_back({number, {principal, interest},
                            checkedAdd(principal, interest), balance});
    }
    return schedule;
}

Money remainingAfterPayments(
    Money initialPrincipal, const std::vector<PaymentSplit>& paid)
{
    if (initialPrincipal < 0)
        throw std::invalid_argument("Negative outstanding principal");
    Money remaining = initialPrincipal;
    for (const auto& payment : paid)
    {
        validatePayment(remaining, payment);
        remaining -= payment.principal;
    }
    return remaining;
}

PaymentPostingPlan planClearingPayment(
    std::int64_t fundingAccountId, std::int64_t clearingAccountId,
    Money outstandingPrincipal, PaymentSplit payment)
{
    if (fundingAccountId <= 0 || clearingAccountId <= 0 ||
        fundingAccountId == clearingAccountId)
        throw std::invalid_argument("Invalid clearing account configuration");
    validatePayment(outstandingPrincipal, payment);

    PaymentPostingPlan plan{{}, outstandingPrincipal - payment.principal};

    if (payment.principal > 0)
        plan.postings.push_back({Posting::Type::Transfer,
            Posting::Purpose::FundingPrincipal,
            fundingAccountId, clearingAccountId, payment.principal});

    if (payment.interest > 0)
        plan.postings.push_back({Posting::Type::Withdrawal,
            Posting::Purpose::InterestExpense,
            fundingAccountId, 0, payment.interest});

    if (payment.principal > 0)
        plan.postings.push_back({Posting::Type::Withdrawal,
            Posting::Purpose::PrincipalExpense,
            clearingAccountId, 0, payment.principal});

    return plan;
}
}
