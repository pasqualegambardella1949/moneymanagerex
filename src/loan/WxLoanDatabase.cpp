/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "WxLoanDatabase.h"

#include "model/AccountModel.h"
#include "model/TrxModel.h"

#include <wx/wxsqlite3.h>
#include <stdexcept>
#include <type_traits>

namespace mmex::loan
{
namespace
{
wxString wxText(const std::string& text)
{
    return wxString::FromUTF8(text.data(), text.size());
}

void bind(wxSQLite3Statement& stmt, const SqlRow& params)
{
    for (std::size_t i = 0; i < params.size(); ++i)
    {
        const int index = static_cast<int>(i + 1);
        std::visit([&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T,std::monostate>)
                stmt.BindNull(index);
            else if constexpr (std::is_same_v<T,Id>)
                stmt.Bind(index,wxLongLong(static_cast<wxLongLong_t>(value)));
            else if constexpr (std::is_same_v<T,double>)
                stmt.Bind(index,value);
            else
                stmt.Bind(index,wxText(value));
        },params[i]);
    }
}

void requireUnlocked(TrxModel& model, const TrxData& trx)
{
    const auto* source = AccountModel::instance().get_idN_data_n(trx.m_account_id);
    if (!source || model.is_locked(trx))
        throw std::runtime_error("Loan posting source is missing or locked");
    if (trx.is_transfer())
    {
        const auto* destination = AccountModel::instance().get_idN_data_n(trx.m_to_account_id_n);
        if (!destination || destination->is_locked_for(trx.m_date()))
            throw std::runtime_error("Loan transfer destination is missing or locked");
    }
}

PostingUpdater existingPostingUpdater(TrxModel& model)
{
    return [&model](Id id,const LoanRecord& loan,const PaymentRecord& payment,const Posting& posting) {
        const auto* existing = model.get_idN_data_n(static_cast<wxLongLong_t>(id));
        if (!existing || existing->is_deleted())
            throw std::runtime_error("Missing or deleted loan transaction");
        // Work on a copy: preserve notes, number, color, tags, attachments and ID.
        // Keep the original time of day even when moving to a new date.
        TrxData trx(*existing);
        requireUnlocked(model,trx);
        const auto date = wxText(payment.request.date);
        if (trx.m_isoDate() != date)
            trx.m_datetime = mmDateTime(date+"T"+trx.m_isoTime());
        requireUnlocked(model,trx);
        trx.m_status = TrxStatus(payment.voided?TrxStatus::e_void:TrxStatus::e_unreconciled);
        trx.m_amount = static_cast<double>(posting.amount)/static_cast<double>(loan.minorScale);
        if (trx.is_transfer()) trx.m_to_amount = trx.m_amount;
        const auto* saved = model.save_trx_n(trx);
        if (!saved || static_cast<Id>(saved->m_id.GetValue()) != id)
            throw std::runtime_error("MMEX failed to update loan transaction");
    };
}

template<class Operation>
PaymentReceipt withTrxModel(wxSQLite3Database& db, Operation operation)
{
    WxLoanDatabase adapter(db);
    LoanModel model(adapter);
    auto& trxModel = TrxModel::instance();
    try
    {
        return operation(model,trxModel);
    }
    catch (...)
    {
        // LoanModel rolls back its savepoint before this catch. TrxModel may
        // already have cached successful writes that were then rolled back.
        trxModel.reset_cache();
        throw;
    }
}
}

SqlRows WxLoanDatabase::query(const std::string& sql, const SqlRow& params)
{
    auto stmt = m_db.PrepareStatement(wxText(sql));
    bind(stmt,params);
    auto result = stmt.ExecuteQuery();
    SqlRows rows;
    while (result.NextRow())
    {
        SqlRow row;
        for (int i = 0; i < result.GetColumnCount(); ++i)
        {
            switch (result.GetColumnType(i))
            {
            case WXSQLITE_NULL: row.emplace_back(std::monostate{}); break;
            case WXSQLITE_INTEGER: row.emplace_back(static_cast<Id>(result.GetInt64(i).GetValue())); break;
            case WXSQLITE_FLOAT: row.emplace_back(result.GetDouble(i)); break;
            case WXSQLITE_TEXT: {
                const auto utf8 = result.GetString(i).ToUTF8();
                row.emplace_back(utf8.data() ? std::string(utf8.data(),utf8.length()) : std::string{});
                break;
            }
            default: throw std::runtime_error("Unsupported SQL value in loan model");
            }
        }
        rows.push_back(std::move(row));
    }
    result.Finalize();
    stmt.Finalize();
    return rows;
}

void WxLoanDatabase::execute(const std::string& sql, const SqlRow& params)
{
    auto stmt = m_db.PrepareStatement(wxText(sql));
    bind(stmt,params);
    stmt.ExecuteUpdate();
    stmt.Finalize();
}

PaymentReceipt postUsingTrxModel(wxSQLite3Database& db, Id loanId,const PaymentRequest& request)
{
    return withTrxModel(db,[&](LoanModel& model,TrxModel& trxModel) {
        return model.postPayment(loanId,request,
            [&trxModel](const LoanRecord& loan,const PaymentRecord& payment,const Posting& posting) {
                TrxData trx;
                trx.m_datetime = mmDateTime(wxText(payment.request.date+"T00:00:00"));
                const bool transfer = posting.type == Posting::Type::Transfer;
                trx.m_type = TrxType(transfer?TrxType::e_transfer:TrxType::e_withdrawal);
                trx.m_status = TrxStatus(TrxStatus::e_unreconciled);
                trx.m_account_id = static_cast<wxLongLong_t>(posting.accountId);
                trx.m_to_account_id_n = static_cast<wxLongLong_t>(transfer?posting.toAccountId:-1);
                trx.m_payee_id_n = static_cast<wxLongLong_t>(transfer?-1:payment.payeeId);
                trx.m_category_id_n = static_cast<wxLongLong_t>(transfer?-1:
                    (posting.purpose==Posting::Purpose::PrincipalExpense?
                     payment.principalCategoryId:payment.interestCategoryId));
                trx.m_amount = static_cast<double>(posting.amount)/static_cast<double>(loan.minorScale);
                trx.m_to_amount = transfer?trx.m_amount:0.0;
                requireUnlocked(trxModel,trx);
                const auto* saved = trxModel.save_trx_n(trx);
                if (!saved) throw std::runtime_error("MMEX failed to save loan transaction");
                return static_cast<Id>(saved->m_id.GetValue());
            });
    });
}

PaymentReceipt editUsingTrxModel(wxSQLite3Database& db, Id paymentId,
                                 const std::string& date, PaymentSplit split)
{
    return withTrxModel(db,[&](LoanModel& model,TrxModel& trxModel) {
        return model.editPayment(paymentId,date,split,existingPostingUpdater(trxModel));
    });
}

PaymentReceipt voidUsingTrxModel(wxSQLite3Database& db, Id paymentId)
{
    return withTrxModel(db,[&](LoanModel& model,TrxModel& trxModel) {
        return model.voidPayment(paymentId,existingPostingUpdater(trxModel));
    });
}

PaymentReceipt restoreUsingTrxModel(wxSQLite3Database& db, Id paymentId)
{
    return withTrxModel(db,[&](LoanModel& model,TrxModel& trxModel) {
        return model.restorePayment(paymentId,existingPostingUpdater(trxModel));
    });
}
}
