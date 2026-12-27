/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "LoanModel.h"

namespace mmex::loan
{
// Only for a newly opened, disposable in-memory SQLite connection.
// Never pass the active MMEX database to this demo.
class LoanPreviewSession
{
public:
    LoanPreviewSession(LoanDatabase& db, const std::string& schema);
    LoanModel& model() { return m_model; }
    Id create(LoanRecord loan);
    PaymentReceipt post(Id loanId, PaymentRequest request);
    PaymentReceipt edit(Id paymentId, const std::string& date, PaymentSplit split);
    PaymentReceipt cancel(Id paymentId);
    PaymentReceipt restore(Id paymentId);
    SqlRows ledger(Id loanId);
    // Exact sums of active postings, computed from the actual fixture ledger.
    Money accountMovement(Id accountId);
    Money expenses(Id loanId);
private:
    LoanDatabase& m_db;
    LoanModel m_model;
    PostingWriter writer();
    PostingUpdater updater();
};

std::string installmentDate(const std::string& firstDue, unsigned number);
Money previewParseMoney(std::string value);
std::string previewFormatMoney(Money amount);
}
