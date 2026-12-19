/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "LoanCalculator.h"
#include <functional>
#include <optional>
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
    unsigned remainingMonths = 0;
    std::string firstDueDate;
};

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

class LoanModel
{
public:
    explicit LoanModel(LoanDatabase& database) : m_db(database) {}

    Id createLoan(const LoanRecord& loan);
    LoanRecord getLoan(Id id);
    std::vector<LoanRecord> listLoans();
    std::vector<PaymentRecord> listPayments(Id loanId);
    std::vector<Id> paymentTransactions(Id paymentId);
    Money outstandingPrincipal(Id loanId);
    PaymentReceipt postPayment(Id loanId, const PaymentRequest& request, const PostingWriter& writer);

private:
    LoanDatabase& m_db;
    void validateAccounts(const LoanRecord& loan);
    void validateGroup(const LoanRecord& loan, const PaymentRecord& payment);
};
}
