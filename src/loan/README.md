# Loan amortization prototype (issue #7937)

This is a development prototype, not an enabled production MMEX feature.

## Assumptions
- Fixed nominal annual rate (not APR/TAEG); payment schedule is independent of installment count.
- Integer minor units; end-of-period interest rounded to the nearest minor unit;
  final installment adjusted for rounding. A lender's actual schedule may differ.
- Loans already in progress start from the verified outstanding principal and
  remaining installment count. New loans start from their original principal.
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
to existing transaction handling are made by this prototype. The loan sources
are compiled into MMEX but are not invoked by its normal user-facing flows.

## Experimental database schema

The next prototype step adds `LoanSchema.sql` and
`test/LoanSchemaTest.py`. The schema is not applied on startup and does
not change MMEX's database version (currently 21).

| Table | Responsibility |
| --- | --- |
| LOAN_V1 | Loan parameters, baseline outstanding principal, currency, linked bank and zero-balance clearing account, default categories |
| LOANPAYMENT_V1 | One payment event, actual principal/interest in integer minor units, date, snapshot of payment categories and funding account, stable occurrence key and installment number |
| LOANPAYMENTTRX_V1 | One link per posted transaction, with unique roles within the payment and no reuse of transaction IDs |

The outstanding liability is the positive baseline principal minus the sum of
principal from fully valid posted payment groups. Display it as negative when
computing liabilities. No additional withdrawal or deposit changes the liability.
Do not overwrite the baseline or count the clearing account's balance as debt.
Planned installment dates and future projections do not reduce outstanding debt.
Cash-flow reports should show both payment categories by default, with a separate
opt-in debt-residual display. Net worth must incorporate the liability once.

Test using Python 3 (standard library only):

```sh
python3 src/loan/test/LoanSchemaTest.py
```

This applies the proposed schema to a fresh **in-memory** database created
from MMEX's actual `src/table/tables_en.sql`, with foreign keys enabled.
It exercises atomic posting and rollback, duplicate occurrence protection,
partial and interest-only payments, edit/void/restore of unreconciled groups,
and integrity checks for independent modification or partial voiding.

The Python reference writer is test code, not a component of MMEX. The actual
application needs corresponding C++ transactions, validation and lifecycle
hooks. Do not execute the experimental schema against a real .mmb file.
SQLite foreign keys are enabled in the fixture; the application must not rely
on them being enabled today. Existing database records and schema version are
tested for preservation. Changing loan currency or clearing account after
posting is not supported. The production integration must guard this, reconcile
as a group, and check conversion/rounding at the MMEX numeric boundary.

Before activating a production migration, the canonical definitions and version
upgrade must be added to the separate MMEX `database` submodule using its
generation process. Its table definitions and generated headers have deliberately
not been modified here. No user-facing UI or report change has been made.

## C++ persistence model

`LoanModel.h/.cpp` implements the SQL-backed loan model against the experimental
tables: create/read/list loans, retrieve actual payment history and linked
transaction IDs, calculate outstanding principal, and atomically post a payment.
It validates account currency, scale, open state, categories, payee, dates,
payment amount, stable occurrence key and payment-to-ledger consistency. It
rejects unrelated movements on the technical clearing account before posting.

`WxLoanDatabase.h/.cpp` adapts the already-open MMEX wxSQLite3 database.
The experimental `postUsingTrxModel` entry point saves the normal MMEX
transactions through the existing TrxModel, inside the loan savepoint. It
checks locked statement dates and resets the transaction cache after failed
posting. The caller must pass the same active database used by MMEX's model
singletons and must not commit inside a posting callback. A failed
connection-level rollback raises a distinct `LoanRollbackError`; the caller
must stop using the connection and close/recover it before continuing.

The source files are listed in the desktop CMake target but the entry point
is not called by any normal transaction, UI or scheduler. It must not be used
on a database without the new schema installed by a future migration.
Independent alteration of a linked row is detected, not silently treated as
a valid payment.

## Payment lifecycle (C++)

The model now provides `getPayment`, `paymentForTransaction`, `editPayment`,
`voidPayment`, and `restorePayment`. The latter three operate on a complete
payment group in one SQLite savepoint.

* Editing changes the payment date, principal and interest while preserving
  the occurrence key, installment number, historical account/category/payee
  snapshot, transaction IDs and unrelated transaction metadata. The updated
  principal replaces the old principal instead of being counted twice.
  An edit that would add or remove a posting role (for example changing a
  capital-plus-interest payment to principal only) is explicitly rejected.
  Payments originally made with only one nonzero component can still be
  edited, voided and restored.
* Cancellation is a reversible **Void** operation, not a move to the deleted
  transactions bin or a physical DELETE. Every linked transaction has status
  `V` and the payment state becomes `Voided`. Its principal no longer reduces
  the residual liability, its linked cash flows are invalid, and its unique
  installment/key remains reserved. Use restore, not a second posting.
* Restoration puts the entire group back into `Posted` / unreconciled status,
  preserving its IDs and amounts, only if the principal still fits within the
  current unpaid balance after other payments.
* Only groups consisting entirely of ordinary unreconciled transactions may
  be edited or voided; a fully voided group may be restored. Reconciled,
  follow-up, duplicate, deleted, partially voided or inconsistent groups are
  rejected. The adapter checks both the original and new transaction dates
  against account locks, including both ends of a transfer.
* The adapter entry points `editUsingTrxModel`, `voidUsingTrxModel`, and
  `restoreUsingTrxModel` update existing `TrxData` through `TrxModel::save_trx_n`
  and reset its cache on failure. As with posting, callers must pass the active
  database connection, handle connection-level failure, and refresh journals
  after success. No ordinary transaction path has been changed yet.

Before enabling the new schema/feature, the existing independent transaction
edit, delete, purge, restore, status change, bulk edit, import and account
deletion paths must refuse or route linked records through the loan model.
`paymentForTransaction` provides the reverse lookup for those guards; it is
not itself a guard and requires the loan schema. Reconciliation as a group,
report filtering, account visibility, multi-currency and safe role-changing
edits remain to be designed. The UI must label cancellation as reversible;
support for permanent deletion of a linked payment is deliberately deferred.

Run native SQLite integration tests from the repository root (requires SQLite
development headers and library):

```sh
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
    src/loan/LoanCalculator.cpp src/loan/LoanSchedule.cpp src/loan/LoanModel.cpp \
    src/loan/LoanPreviewSession.cpp src/loan/test/LoanModelTest.cpp -lsqlite3 -o loan-model-test
./loan-model-test
```

These tests use the real SQLite engine and the existing generated MMEX schema,
in memory. They exercise the same C++ persistence model, test a posting writer
and updater against the ordinary transaction table, and cover retrieval, full
and partial repayment, duplicate prevention, rollback after a partial write,
independent ledger alteration and technical-account protection. Additional
lifecycle scenarios cover preservation of unrelated records/metadata and IDs,
editing dates and amounts, cancellation and restoration, protected statuses,
rejected overpayment and role changes, one-component payments, atomic rollback
of each lifecycle operation, and explicit handling of a failed rollback.
The wxSQLite3 adapter and TrxModel integration require a full desktop
build/test; the native fixture does not compile or exercise them.

## Desktop preview (isolated)

Open **Tools → Mortgages and Loans (Preview)** in the experimental branch build.
This native wxWidgets dialog opens an empty, private in-memory SQLite connection;
it never calls the active MMEX database or the singleton transaction models. It
creates a compact fixture with fictional EUR accounts Pinco and Pallino, payees
and categories. It uses the actual LoanModel, calculator and LoanSchema.sql
(CMake embeds the schema at build time), with a fixture-only SQL posting writer.
The ordinary MMEX journal, reports, migration and transaction-edit paths remain
unchanged. All demo data is discarded when closing the window.

- Create a loan from the outstanding principal, fixed annual nominal rate,
  installment count, payment schedule, dates, funding account, payee and categories.
  A separate zero-opening-balance clearing account is created automatically.
- The total actual debt and sum of next forecast payments are shown above the
  list. The original theoretical plan is deliberately not recalculated when
  recorded payments differ from the forecast. The selected recurrence drives
  forecast dates and pre-fills the actual payment dialog; monthly fixed-day
  dates clamp to the length of each subsequent month.
- Select an installment, enter the actual principal/interest amounts, inspect
  the generated posting preview, and confirm. The test transactions tab shows
  persisted rows from the fixture ledger, including voided rows. The Payments
  tab permits editing, voiding and restoring a whole group; Extra payment is
  also available. Actual balances and expenses exclude voided transactions.
- For the discussion's EUR 550 test, create a loan with remaining principal
  EUR 500, select its single forecast installment and enter the actual
  principal EUR 500 and interest EUR 50 (the nominal rate is independent of
  this manually supplied actual split). After confirmation, check the three
  rows: transfer EUR 500, bank withdrawal EUR 50, clearing withdrawal EUR 500.
  Actual debt becomes EUR 0, bank movement is EUR -550, clearing movement is
  EUR 0, actual expenses EUR 550. Void and restore from Payments. Reopening the
  dialog should start with no loans. Check ordinary MMEX data is unchanged.

This is not a production-ready mortgage manager. Fictitious accounts are not
selectable from the real account list, the real reports do not see the preview
transactions, and no debt is inserted into the real balance sheet. Before
production integration, the migration, real account/category selectors,
transaction guards, reconciliation and report visibility rules still need work.


### Payment schedule (experimental preview)

Installments is the number of payments in the configured forecast (not months).
Payment schedule is independent. Fixed month days clamp to month length without
losing the anchor; explicit day 1–31 and end-of-month are supported. Intervals
may be in days, weeks or months. Ordinal weekdays and first/last weekdays
(Monday–Friday, excluding weekends only) and explicit custom dates are supported.
The first due date must match the chosen recurrence; custom dates must have exactly
Installments entries and be strictly increasing. Holidays are not automatically
adjusted. No existing payment date or split is changed by the forecast.

Nominal periodic interest reproduces the original monthly calculation at a
one-month interval, and uses TAN × N/12 for N months or TAN × N/52 for N weeks.
It treats the first period as regular, as in build 24. Actual/365 Fixed uses
TAN × actual days/365, including the first interval from the balance date;
it is required for daily intervals and custom dates. The level payment is
obtained by discounting each due payment by its interval rate. Rounding is
in minor units; the last payment clears the debt. Plans that cannot retain
the requested count with positive rounded installments are rejected instead
of silently shortening the plan. These are forecast conventions, not a claim
about any lender's contractual terms.

Only the disposable experimental LOAN_V1 schema has new schedule fields. The
legacy REMAININGMONTHS column stores the count for fixture compatibility.
No database migration, report change or production transaction change is made.

Run the new pure C++17 suite from the repository root:

```sh
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
    src/loan/LoanCalculator.cpp src/loan/LoanSchedule.cpp src/loan/test/LoanScheduleTest.cpp \
    -o loan-schedule-test
./loan-schedule-test
```
