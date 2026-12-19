# Loan amortization prototype (issue #7937)

This is the first development step, not an enabled MMEX feature.

## Assumptions
- Monthly payments, fixed nominal annual rate (not APR/TAEG).
- Integer minor units; end-of-period interest rounded to the nearest minor unit;
  final installment adjusted for rounding. A lender's actual schedule may differ.
- Loans already in progress start from the verified outstanding principal and
  remaining duration. New loans start from their original principal.
- All accounts in this prototype use the same currency.

## Proposed clearing-account posting plan

The bank account starts with EUR 2,000, the technical loan clearing account
starts at zero, and the separately tracked loan liability is EUR 500.

For a payment of EUR 550:

| Type | Account | Destination | EUR |
| --- | --- | --- | ---: |
| Transfer | Bank | Clearing | 500 |
| Withdrawal | Bank | - | 50 |
| Withdrawal | Clearing | - | 500 |

The bank closes at EUR 1,450, the clearing account returns to zero and
outstanding principal becomes zero. The total withdrawals are EUR 550.
The principal repayment and interest can use separate categories.
The outstanding loan liability is **not** the clearing-account balance.

A report aggregating all relevant accounts includes both withdrawals. A
report filtered to the bank alone currently includes only the interest;
integration must include the linked clearing expense when appropriate, without
double counting. Account visibility cannot suppress the expense. Loan balances
should be optional display items in cash-flow reports but included exactly once
when calculating net worth.

There is also a reconciliation tradeoff: the bank statement has one debit of
EUR 550, while this proposed posting scheme produces two bank entries.
The transaction group must be linked, matched and reconciled as a single payment.
An alternative to investigate is a single bank withdrawal split into categories
and linked to a loan liability record.

## Run the standalone prototype
From the repository root, using a C++17 compiler:

```sh
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
    src/loan/LoanCalculator.cpp src/loan/test/LoanCalculatorTest.cpp \
    -o loan-test
./loan-test
```

With Visual Studio Developer Command Prompt (MSVC):

```bat
cl /std:c++17 /EHsc /W4 /WX /utf-8 src\loan\LoanCalculator.cpp src\loan\test\LoanCalculatorTest.cpp /Fe:loan-test.exe
loan-test.exe
```

The test models ordinary MMEX same-currency account flows and expense
aggregation. It does not execute MMEX's actual reports or database operations.

## Next steps
1. Specify the persistent loan and payment group model and database migration.
2. Persist each group atomically, prevent double posting, and handle edit,
   void, deletion, restore, import matching and reconciliation.
3. Derive remaining principal from actual valid principal payments, not from
   a mutable opening balance or the projected schedule.
4. Add account configuration, scheduled installment execution, and a loan panel.
5. Integrate and regression-test filtered expenses, balances and net worth.
6. Extend for other calculation methods, early repayment, fees, day-count
   conventions and multi-currency loans when designed.

No database migration, UI changes, scheduled transaction integration, or changes
to existing transaction handling are made by this prototype. The production
MMEX build does not use this module yet.
