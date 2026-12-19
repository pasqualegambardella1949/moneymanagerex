/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <cstdint>
#include <vector>

namespace mmex::loan
{
// Amounts are integer minor units, e.g. cents for EUR.
// The lender's actual rounding and interest conventions may differ.
using Money = std::int64_t;

struct PaymentSplit
{
    Money principal;
    Money interest;
};

struct Installment
{
    unsigned number;
    PaymentSplit split;
    Money payment;
    Money remainingPrincipal;
};

// Nominal annual interest rate as a percentage (3.0 means 3%).
// Monthly, fixed rate, end-of-period payments. The last installment
// is adjusted to eliminate rounding differences.
std::vector<Installment> frenchSchedule(
    Money remainingPrincipal, double annualNominalPercent, unsigned months);

// Return the outstanding principal after actual payments (not scheduled ones).
// Interest does not reduce principal.
Money remainingAfterPayments(
    Money initialPrincipal, const std::vector<PaymentSplit>& paid);

struct Posting
{
    enum class Type { Transfer, Withdrawal };
    enum class Purpose { FundingPrincipal, PrincipalExpense, InterestExpense };

    Type type;
    Purpose purpose;
    std::int64_t accountId;
    std::int64_t toAccountId; // 0 for withdrawals (no destination)
    Money amount;
};

struct PaymentPostingPlan
{
    std::vector<Posting> postings;
    Money remainingPrincipal;
};

// Proof of concept: ordinary MMEX transactions, zero-balance clearing account,
// and a separately tracked loan liability. A caller must persist the complete
// plan and link it to ONE payment in a single database transaction.
PaymentPostingPlan planClearingPayment(
    std::int64_t fundingAccountId, std::int64_t clearingAccountId,
    Money outstandingPrincipal, PaymentSplit payment);
}
