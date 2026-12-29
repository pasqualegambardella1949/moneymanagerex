/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../LoanCalculator.h"

#include <iostream>
#include <stdexcept>
#include <string>

using namespace mmex::loan;

namespace
{
unsigned passed = 0;
void check(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
    ++passed;
}

template<class Callable>
void rejects(Callable call, const char* message)
{
    try { call(); }
    catch (const std::invalid_argument&) { ++passed; return; }
    throw std::runtime_error(message);
}

void testSchedule()
{
    const auto schedule = frenchSchedule(15000000, 3.0, 300);
    check(schedule.size() == 300, "Expected 300 monthly installments");
    check(schedule.front().payment == 71132, "Expected first payment EUR 711.32");
    check(schedule.front().split.interest == 37500, "Expected first interest EUR 375.00");
    check(schedule.back().remainingPrincipal == 0, "Final balance must be zero");

    Money principal = 0;
    for (const auto& row : schedule)
    {
        check(row.payment == row.split.principal + row.split.interest,
              "Principal plus interest must equal installment");
        principal += row.split.principal;
    }
    check(principal == 15000000, "Principal repaid must equal starting capital");

    const auto zero = frenchSchedule(10000, 0, 3);
    check(zero.size() == 3 && zero[0].payment == 3333 &&
        zero[2].payment == 3334 && zero[2].remainingPrincipal == 0,
        "Zero-rate rounding adjustment");

    const auto existing = frenchSchedule(50000, 12.0, 1);
    check(existing.front().payment == 50500, "Amortize an existing loan from its residual balance");
    rejects([] { frenchSchedule(50000, -1, 12); }, "Negative nominal rate");
    rejects([] { frenchSchedule(50000, 3, 0); }, "Zero duration");
    rejects([] { frenchSchedule(0, 3, 12); }, "Zero principal");
}

void testClearing()
{
    const auto plan = planClearingPayment(1, 2, 50000, {50000, 5000});
    check(plan.postings.size() == 3, "Three postings for principal and interest");
    check(plan.remainingPrincipal == 0, "Loan must be paid in full");
    check(plan.postings[0].type == Posting::Type::Transfer &&
        plan.postings[0].accountId == 1 && plan.postings[0].toAccountId == 2 &&
        plan.postings[0].amount == 50000, "Principal funding transfer");

    // Reproduce ordinary same-currency MMEX cash movements and withdrawal
    // aggregation. This is not a test of the actual MMEX report implementation.
    Money bank = 200000, clearing = 0, expenses = 0, bankExpenses = 0;
    for (const auto& row : plan.postings)
    {
        if (row.accountId == 1) bank -= row.amount;
        if (row.accountId == 2) clearing -= row.amount;
        if (row.type == Posting::Type::Transfer && row.toAccountId == 2)
            clearing += row.amount;
        if (row.type == Posting::Type::Withdrawal)
        {
            expenses += row.amount;
            if (row.accountId == 1) bankExpenses += row.amount;
        }
    }

    check(bank == 145000, "Bank account debited EUR 550");
    check(clearing == 0, "Clearing account must return to zero");
    check(expenses == 55000, "All-accounts expense report includes EUR 550");
    check(bankExpenses == 5000, "Bank-only report requires special handling");
    check(bank - plan.remainingPrincipal == 145000, "Net worth reflects interest only");

    const auto free = planClearingPayment(1, 2, 50000, {50000, 0});
    check(free.postings.size() == 2, "Do not create a zero-interest withdrawal");
    // Reproduce the two manual build-25 extra-payment scenarios in minor units.
    for (const Money outstanding : {Money(500000), Money(918934)})
    {
        const auto extra = planClearingPayment(1, 2, outstanding, {100000, 0});
        check(extra.remainingPrincipal == outstanding - 100000,
            "Partial extra repayment reduces actual debt by principal only");
        check(extra.postings.size() == 2, "Extra principal needs exactly two postings");
        check(extra.postings[0].type == Posting::Type::Transfer &&
            extra.postings[0].purpose == Posting::Purpose::FundingPrincipal &&
            extra.postings[0].accountId == 1 && extra.postings[0].toAccountId == 2 &&
            extra.postings[0].amount == 100000, "Extra payment funding transfer");
        check(extra.postings[1].type == Posting::Type::Withdrawal &&
            extra.postings[1].purpose == Posting::Purpose::PrincipalExpense &&
            extra.postings[1].accountId == 2 && extra.postings[1].amount == 100000,
            "Extra payment clears the technical account");
    }
    const auto onlyInterest = planClearingPayment(1, 2, 50000, {0, 5000});
    check(onlyInterest.postings.size() == 1 &&
        onlyInterest.remainingPrincipal == 50000, "Interest-only payment");
    rejects([] { planClearingPayment(1, 1, 50000, {50000, 5000}); }, "Same account");
    rejects([] { planClearingPayment(1, 2, 50000, {50001, 5000}); }, "Overpayment");
    rejects([] { planClearingPayment(1, 2, 50000, {0, 0}); }, "Zero payment");

    check(remainingAfterPayments(150000, {{50000, 5000}, {40000, 4500}}) == 60000,
        "Two actual payments");
    check(remainingAfterPayments(150000, {{50000, 5000}, {35000, 4500}}) == 65000,
        "Recalculate after editing actual principal");
    check(remainingAfterPayments(150000, {{50000, 5000}}) == 100000,
        "Recalculate after removing payment");
    check(remainingAfterPayments(150000, {}) == 150000, "No payments");
}

}

int main()
{
    try
    {
        testSchedule();
        testClearing();
        std::cout << "PASS: " << passed << " checks\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
