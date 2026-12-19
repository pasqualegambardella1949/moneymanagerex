/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "LoanModel.h"

class wxSQLite3Database;

namespace mmex::loan
{
// Non-owning adapter for the currently open MMEX database.
// Do not call LoanModel until the new tables have been migrated.
class WxLoanDatabase final : public LoanDatabase
{
public:
    explicit WxLoanDatabase(wxSQLite3Database& db) : m_db(db) {}
    SqlRows query(const std::string& sql, const SqlRow& params = {}) override;
    void execute(const std::string& sql, const SqlRow& params = {}) override;

private:
    wxSQLite3Database& m_db;
};

// Experimental app adapter. The supplied db must be the same active database
// used by AccountModel and TrxModel. The UI must refresh journals after success.
PaymentReceipt postUsingTrxModel(wxSQLite3Database& db, Id loanId,
                                 const PaymentRequest& request);
PaymentReceipt editUsingTrxModel(wxSQLite3Database& db, Id paymentId,
                                 const std::string& date, PaymentSplit split);
PaymentReceipt voidUsingTrxModel(wxSQLite3Database& db, Id paymentId);
PaymentReceipt restoreUsingTrxModel(wxSQLite3Database& db, Id paymentId);
}
