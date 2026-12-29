/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "LoanSchedule.h"
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>

namespace mmex::loan
{
using Id = std::int64_t;
using SqlValue = std::variant<std::monostate, Id, double, std::string>;
using SqlRow = std::vector<SqlValue>;
using SqlRows = std::vector<SqlRow>;

// Small SQL boundary: MMEX supplies wxSQLite3Database; tests use native SQLite.
// Both callers and posting writers must use the SAME database connection.
class LoanDatabase
{
public:
    virtual ~LoanDatabase() = default;
    virtual SqlRows query(const std::string& sql, const SqlRow& params = {}) = 0;
    virtual void execute(const std::string& sql, const SqlRow& params = {}) = 0;
};

// A failed rollback is not an ordinary validation error. Do not keep using
// the connection for further writes; close/recover it before continuing.
class LoanRollbackError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

struct LoanRecord
{
    Id id = 0;
    std::string name;
    Id clearingAccountId = 0;
    Id fundingAccountId = 0;
    Id currencyId = 0;
    Id minorScale = 100;
    Id payeeId = 0;
    Id principalCategoryId = 0;
    Id interestCategoryId = 0;
    std::string baseDate;
    Money openingPrincipal = 0;
    double annualNominalPercent = 0;
    unsigned installmentCount = 0;
    std::string firstDueDate;
    PaymentSchedule paymentSchedule{};
};

inline std::vector<ScheduledInstallment> buildLoanPlan(const LoanRecord& loan)
{
    return buildLoanPlan(loan.openingPrincipal,loan.annualNominalPercent,
        loan.installmentCount,loan.baseDate,loan.firstDueDate,loan.paymentSchedule);
}

struct PaymentRequest
{
    std::string key;
    std::optional<Id> installmentNo; // absent for an extra payment
    std::string date;
    PaymentSplit split{};
};

struct PaymentRecord
{
    Id id = 0;
    Id loanId = 0;
    PaymentRequest request;
    Id fundingAccountId = 0;
    Id payeeId = 0;
    Id principalCategoryId = 0;
    Id interestCategoryId = 0;
    bool voided = false;
};

// Read-only adapter for forecasting from persisted payment history. The caller
// may compare the result with outstandingPrincipal(), which validates the ledger.
inline RevisedForecast buildRevisedForecast(const LoanRecord& loan,
    const std::vector<PaymentRecord>& history, ForecastPolicy policy = ForecastPolicy::KeepEndDate)
{
    std::vector<ForecastPayment> events;
    events.reserve(history.size());
    for (const auto& payment:history)
    {
        if (payment.loanId!=loan.id || (payment.request.installmentNo &&
            (*payment.request.installmentNo<=0 || *payment.request.installmentNo>static_cast<Id>(loan.installmentCount))))
            throw std::invalid_argument("Payment does not belong to this forecast");
        events.push_back({payment.request.installmentNo?static_cast<unsigned>(*payment.request.installmentNo):0u,
            payment.request.date,payment.request.split,payment.voided});
    }
    return reviseLoanPlan(loan.openingPrincipal,loan.annualNominalPercent,loan.installmentCount,
        loan.baseDate,loan.firstDueDate,loan.paymentSchedule,events,policy);
}

struct PaymentReceipt
{
    Id paymentId;
    Money remainingPrincipal;
    std::vector<Id> transactionIds;
};

// The writer creates one normal MMEX transaction using TrxModel and returns
// its persistent ID. It MUST NOT commit/release the enclosing savepoint.
// If writing via a cached model, the caller must reset its caches after rollback.
// The SQL test implementation writes directly only to its isolated fixture.
using PostingWriter = std::function<Id(const LoanRecord&, const PaymentRecord&, const Posting&)>;

// Update the EXISTING transaction with this ID, keeping unrelated metadata.
// The payment describes the desired state (voided or posted), date and split.
// A callback must throw if it cannot save; it must not commit the savepoint.
using PostingUpdater = std::function<void(Id, const LoanRecord&, const PaymentRecord&, const Posting&)>;

class LoanModel
{
public:
    explicit LoanModel(LoanDatabase& database) : m_db(database) {}

    Id createLoan(const LoanRecord& loan);
    LoanRecord getLoan(Id id);
    std::vector<LoanRecord> listLoans();
    PaymentRecord getPayment(Id paymentId);
    std::vector<PaymentRecord> listPayments(Id loanId);
    std::vector<Id> paymentTransactions(Id paymentId);
    std::optional<Id> paymentForTransaction(Id transactionId);
    Money outstandingPrincipal(Id loanId);
    PaymentReceipt postPayment(Id loanId, const PaymentRequest& request, const PostingWriter& writer);
    // Keep the occurrence key, snapshot categories/accounts and transaction IDs.
    // For now only edits that retain the original set of posting roles are supported.
    PaymentReceipt editPayment(Id paymentId, const std::string& date, PaymentSplit split,
                               const PostingUpdater& updater);
    // Reversible logical cancellation. A voided occurrence cannot be posted twice.
    PaymentReceipt voidPayment(Id paymentId, const PostingUpdater& updater);
    PaymentReceipt restorePayment(Id paymentId, const PostingUpdater& updater);

private:
    LoanDatabase& m_db;
    void validateAccounts(const LoanRecord& loan);
    void validateTechnicalAccount(const LoanRecord& loan);
    void validateGroup(const LoanRecord& loan, const PaymentRecord& payment);
    void validateMutablePayment(const LoanRecord& loan, const PaymentRecord& payment);
    PaymentReceipt updatePayment(const LoanRecord& loan, const PaymentRecord& payment,
                                 Money availablePrincipal, const PostingUpdater& updater);
    PaymentReceipt setVoided(Id paymentId, bool voided, const PostingUpdater& updater);
};
}
