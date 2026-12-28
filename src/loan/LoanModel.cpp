/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "LoanModel.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <set>
#include <stdexcept>

namespace mmex::loan
{
namespace
{
constexpr auto loanColumns =
    "LOANID,NAME,CLEARINGACCOUNTID,FUNDINGACCOUNTID,CURRENCYID,MINORSCALE,"
    "PAYEEID,PRINCIPALCATEGID,INTERESTCATEGID,BASEDATE,OPENINGPRINCIPALMINOR,"
    "ANNUALNOMINALPERCENT,REMAININGMONTHS,FIRSTDUEDATE,"
    "SCHEDULEKIND,SCHEDULEINTERVAL,SCHEDULEMONTHDAY,SCHEDULEORDINAL,SCHEDULEWEEKDAY,INTERESTBASIS,CUSTOMDATES";
constexpr auto paymentColumns =
    "PAYMENTID,LOANID,PAYMENTKEY,KIND,INSTALLMENTNO,PAYMENTDATE,"
    "FUNDINGACCOUNTID,PAYEEID,PRINCIPALCATEGID,INTERESTCATEGID,PRINCIPALMINOR,INTERESTMINOR,STATE";

Id number(const SqlValue& v) { return std::get<Id>(v); }
bool null(const SqlValue& v) { return std::holds_alternative<std::monostate>(v); }
Id optionalId(const SqlValue& v) { return null(v) ? 0 : number(v); }
std::string str(const SqlValue& v) { return null(v) ? "" : std::get<std::string>(v); }
double real(const SqlValue& v)
{
    if (const auto* n = std::get_if<Id>(&v))
        return static_cast<double>(*n);
    return std::get<double>(v);
}

SqlRow exactlyOne(SqlRows rows)
{
    if (rows.size() != 1)
        throw std::runtime_error("Expected one loan-related record");
    return std::move(rows.front());
}

Id lastId(LoanDatabase& db)
{
    const auto id = number(exactlyOne(db.query("SELECT last_insert_rowid()"))[0]);
    if (id <= 0)
        throw std::runtime_error("Invalid inserted record ID");
    return id;
}

// Unique name in scope of this feature. Nested calls by a writer are forbidden.
// Explicit rollback is important: a destructor cannot report its failure to
// the caller, which must stop using the connection in that case.
template<class Operation>
auto atomicWrite(LoanDatabase& db, Operation operation) -> decltype(operation())
{
    db.execute("SAVEPOINT mmex_loan_write");
    try
    {
        auto result = operation();
        db.execute("RELEASE mmex_loan_write");
        return result;
    }
    catch (...)
    {
        // Never release if ROLLBACK TO failed: release could commit partial data.
        try {
            db.execute("ROLLBACK TO mmex_loan_write");
            db.execute("RELEASE mmex_loan_write");
        } catch (...) {
            std::throw_with_nested(LoanRollbackError(
                "Loan rollback failed; stop using this database connection"));
        }
        throw;
    }
}

bool validDate(const std::string& date)
{
    if (date.size() != 10 || date[4] != '-' || date[7] != '-')
        return false;
    for (std::size_t i = 0; i < date.size(); ++i)
        if (i != 4 && i != 7 && (date[i] < '0' || date[i] > '9'))
            return false;
    int y = std::stoi(date.substr(0, 4)), m = std::stoi(date.substr(5, 2));
    int d = std::stoi(date.substr(8, 2));
    if (y < 1 || m < 1 || m > 12 || d < 1)
        return false;
    constexpr int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return d <= days[m-1] + (m == 2 && y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
}

LoanRecord readLoan(const SqlRow& row)
{
    return {number(row.at(0)), str(row.at(1)), number(row.at(2)), number(row.at(3)),
        number(row.at(4)), number(row.at(5)), number(row.at(6)), number(row.at(7)),
        number(row.at(8)), str(row.at(9)), number(row.at(10)), real(row.at(11)),
        static_cast<unsigned>(number(row.at(12))), str(row.at(13)),
        {static_cast<ScheduleKind>(number(row.at(14))), static_cast<unsigned>(number(row.at(15))),
         static_cast<unsigned>(number(row.at(16))), static_cast<unsigned>(number(row.at(17))),
         static_cast<unsigned>(number(row.at(18))), static_cast<InterestBasis>(number(row.at(19))),
         str(row.at(20))}};
}

PaymentRecord readPayment(const SqlRow& row)
{
    std::optional<Id> installment;
    if (!null(row.at(4))) installment = number(row.at(4));
    return {number(row.at(0)), number(row.at(1)),
        {str(row.at(2)), installment, str(row.at(5)), {number(row.at(10)), number(row.at(11))}},
        number(row.at(6)), number(row.at(7)), number(row.at(8)), number(row.at(9)),
        str(row.at(12)) == "Voided"};
}

const char* roleName(Posting::Purpose purpose)
{
    switch (purpose)
    {
    case Posting::Purpose::FundingPrincipal: return "FundingPrincipal";
    case Posting::Purpose::InterestExpense: return "InterestExpense";
    case Posting::Purpose::PrincipalExpense: return "PrincipalExpense";
    }
    throw std::logic_error("Unknown posting role");
}

bool exactAmount(const SqlValue& value, Id scale, Money expected)
{
    if (null(value) || scale <= 0 || expected < 0 || expected > 9007199254740991LL)
        return false;
    const long double scaled = static_cast<long double>(real(value)) * scale;
    // MMEX transaction amounts use double, so check the minor-unit boundary.
    // Reject very large or fractional-cent values rather than concealing a mismatch.
    return std::isfinite(scaled) && std::abs(scaled - expected) < 0.000001L;
}

bool exists(LoanDatabase& db, const char* query, Id id)
{
    return id > 0 && !db.query(query, {id}).empty();
}
}

void LoanModel::validateAccounts(const LoanRecord& loan)
{
    if (loan.clearingAccountId <= 0 || loan.fundingAccountId <= 0 ||
        loan.clearingAccountId == loan.fundingAccountId)
        throw std::invalid_argument("Invalid loan account configuration");
    auto currency = exactlyOne(m_db.query("SELECT SCALE FROM CURRENCYFORMATS_V1 WHERE CURRENCYID=?",
        {loan.currencyId}));
    if (number(currency[0]) != loan.minorScale ||
        (loan.minorScale != 1 && loan.minorScale != 10 && loan.minorScale != 100 &&
         loan.minorScale != 1000 && loan.minorScale != 10000 &&
         loan.minorScale != 100000 && loan.minorScale != 1000000))
        throw std::invalid_argument("Unsupported currency scale");
    for (const auto id : {loan.clearingAccountId, loan.fundingAccountId})
    {
        const auto row = exactlyOne(m_db.query(
            "SELECT CURRENCYID,STATUS,INITIALBAL,ACCOUNTTYPE FROM ACCOUNTLIST_V1 WHERE ACCOUNTID=?", {id}));
        if (number(row[0]) != loan.currencyId || str(row[1]) != "Open")
            throw std::invalid_argument("Closed account or currency mismatch");
        if (id == loan.clearingAccountId &&
            (!exactAmount(row[2], loan.minorScale, 0) || str(row[3]) != "Loan"))
            throw std::invalid_argument("Clearing account must be a zero-opening-balance Loan account");
    }
    if (!m_db.query("SELECT LOANID FROM LOAN_V1 WHERE CLEARINGACCOUNTID=? OR FUNDINGACCOUNTID=?",
                   {loan.fundingAccountId, loan.clearingAccountId}).empty())
        throw std::invalid_argument("Technical loan account cannot fund another loan");
    if (!exists(m_db,"SELECT PAYEEID FROM PAYEE_V1 WHERE PAYEEID=?", loan.payeeId) ||
        !exists(m_db,"SELECT CATEGID FROM CATEGORY_V1 WHERE CATEGID=?", loan.principalCategoryId) ||
        !exists(m_db,"SELECT CATEGID FROM CATEGORY_V1 WHERE CATEGID=?", loan.interestCategoryId))
        throw std::invalid_argument("Missing payee or category");
}

Id LoanModel::createLoan(const LoanRecord& loan)
{
    if (loan.id != 0 || loan.name.find_first_not_of(" \t\r\n") == std::string::npos ||
        !validDate(loan.baseDate) || !validDate(loan.firstDueDate) ||
        loan.firstDueDate < loan.baseDate)
        throw std::invalid_argument("Invalid loan definition");
    // Validate supported amortization parameters using the tested calculation engine.
    buildLoanPlan(loan);
    return atomicWrite(m_db,[&] {
        validateAccounts(loan);
        if (!m_db.query("SELECT TRANSID FROM CHECKINGACCOUNT_V1 WHERE ACCOUNTID=? "
                       "OR (TRANSCODE='Transfer' AND TOACCOUNTID=?) LIMIT 1",
                       {loan.clearingAccountId, loan.clearingAccountId}).empty())
            throw std::invalid_argument("New clearing account must have no existing transactions");
        m_db.execute("INSERT INTO LOAN_V1(NAME,CLEARINGACCOUNTID,FUNDINGACCOUNTID,CURRENCYID,MINORSCALE,"
              "PAYEEID,PRINCIPALCATEGID,INTERESTCATEGID,BASEDATE,OPENINGPRINCIPALMINOR,"
              "ANNUALNOMINALPERCENT,REMAININGMONTHS,FIRSTDUEDATE,"
              "SCHEDULEKIND,SCHEDULEINTERVAL,SCHEDULEMONTHDAY,SCHEDULEORDINAL,SCHEDULEWEEKDAY,INTERESTBASIS,CUSTOMDATES)"
              " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
              {loan.name,loan.clearingAccountId,loan.fundingAccountId,loan.currencyId,loan.minorScale,
               loan.payeeId,loan.principalCategoryId,loan.interestCategoryId,loan.baseDate,
               loan.openingPrincipal,loan.annualNominalPercent,static_cast<Id>(loan.installmentCount),loan.firstDueDate,
               static_cast<Id>(loan.paymentSchedule.kind),static_cast<Id>(loan.paymentSchedule.interval),
               static_cast<Id>(loan.paymentSchedule.monthDay),static_cast<Id>(loan.paymentSchedule.ordinal),
               static_cast<Id>(loan.paymentSchedule.weekday),static_cast<Id>(loan.paymentSchedule.interestBasis),
               loan.paymentSchedule.customDates});
        return lastId(m_db);
    });
}

LoanRecord LoanModel::getLoan(Id id)
{
    return readLoan(exactlyOne(m_db.query(std::string("SELECT ")+loanColumns+" FROM LOAN_V1 WHERE LOANID=?", {id})));
}

std::vector<LoanRecord> LoanModel::listLoans()
{
    std::vector<LoanRecord> loans;
    for (const auto& row : m_db.query(std::string("SELECT ")+loanColumns+" FROM LOAN_V1 ORDER BY LOANID"))
        loans.push_back(readLoan(row));
    return loans;
}

PaymentRecord LoanModel::getPayment(Id paymentId)
{
    return readPayment(exactlyOne(m_db.query(std::string("SELECT ")+paymentColumns+
        " FROM LOANPAYMENT_V1 WHERE PAYMENTID=?", {paymentId})));
}

std::vector<PaymentRecord> LoanModel::listPayments(Id loanId)
{
    std::vector<PaymentRecord> payments;
    for (const auto& row : m_db.query(std::string("SELECT ")+paymentColumns+
         " FROM LOANPAYMENT_V1 WHERE LOANID=? ORDER BY PAYMENTDATE,PAYMENTID", {loanId}))
        payments.push_back(readPayment(row));
    return payments;
}

std::vector<Id> LoanModel::paymentTransactions(Id paymentId)
{
    std::vector<Id> ids;
    for (const auto& row : m_db.query("SELECT TRANSID FROM LOANPAYMENTTRX_V1 WHERE PAYMENTID=? ORDER BY PAYMENTTRXID",
                                    {paymentId}))
        ids.push_back(number(row[0]));
    return ids;
}

std::optional<Id> LoanModel::paymentForTransaction(Id transactionId)
{
    auto rows = m_db.query("SELECT PAYMENTID FROM LOANPAYMENTTRX_V1 WHERE TRANSID=?",
                          {transactionId});
    if (rows.empty()) return std::nullopt;
    return number(exactlyOne(std::move(rows)).at(0));
}

void LoanModel::validateGroup(const LoanRecord& loan, const PaymentRecord& payment)
{
    const auto plan = planClearingPayment(payment.fundingAccountId, loan.clearingAccountId,
                                         loan.openingPrincipal, payment.request.split);
    const auto rows = m_db.query(
        "SELECT l.ROLE,t.TRANSID,t.ACCOUNTID,t.TOACCOUNTID,t.PAYEEID,t.TRANSCODE,"
        "t.TRANSAMOUNT,t.TOTRANSAMOUNT,t.STATUS,t.CATEGID,t.TRANSDATE,t.DELETEDTIME "
        "FROM LOANPAYMENTTRX_V1 l LEFT JOIN CHECKINGACCOUNT_V1 t ON t.TRANSID=l.TRANSID "
        "WHERE l.PAYMENTID=?", {payment.id});
    if (rows.size() != plan.postings.size())
        throw std::runtime_error("Incomplete loan payment group");
    std::set<std::string> seen;
    for (const auto& row : rows)
    {
        const auto role = str(row[0]);
        const auto it = std::find_if(plan.postings.begin(),plan.postings.end(),
            [&role](const Posting& p) { return role == roleName(p.purpose); });
        if (it == plan.postings.end() || !seen.insert(role).second || null(row[1]) ||
            !str(row[11]).empty() || (str(row[8]) == "V") != payment.voided)
            throw std::runtime_error("Missing or partly voided loan transaction");
        const auto& p = *it;
        const bool transfer = p.type == Posting::Type::Transfer;
        const Id dest = optionalId(row[3]);
        if (number(row[2]) != p.accountId ||
            (transfer ? dest != p.toAccountId : dest > 0) ||
            str(row[5]) != (transfer ? "Transfer" : "Withdrawal") ||
            !exactAmount(row[6],loan.minorScale,p.amount) ||
            str(row[10]).substr(0,10) != payment.request.date)
            throw std::runtime_error("Loan payment does not match ledger");
        if (transfer && !exactAmount(row[7],loan.minorScale,p.amount))
            throw std::runtime_error("Incorrect loan transfer destination amount");
        if (!transfer)
        {
            const Id category = p.purpose == Posting::Purpose::PrincipalExpense
                ? payment.principalCategoryId : payment.interestCategoryId;
            if (optionalId(row[9]) != category || optionalId(row[4]) != payment.payeeId)
                throw std::runtime_error("Incorrect loan expense category or payee");
        }
        if (!m_db.query("SELECT SPLITTRANSID FROM SPLITTRANSACTIONS_V1 WHERE TRANSID=? LIMIT 1",
                        {number(row[1])}).empty())
            throw std::runtime_error("Unexpected split on a loan posting");
    }
}

Money LoanModel::outstandingPrincipal(Id loanId)
{
    const auto loan = getLoan(loanId);
    std::vector<PaymentSplit> paid;
    for (const auto& payment : listPayments(loanId))
    {
        validateGroup(loan,payment);
        if (!payment.voided) paid.push_back(payment.request.split);
    }
    return remainingAfterPayments(loan.openingPrincipal,paid);
}

void LoanModel::validateTechnicalAccount(const LoanRecord& loan)
{
    if (!m_db.query(
        "SELECT t.TRANSID FROM CHECKINGACCOUNT_V1 t "
        "LEFT JOIN LOANPAYMENTTRX_V1 l ON l.TRANSID=t.TRANSID "
        "LEFT JOIN LOANPAYMENT_V1 p ON p.PAYMENTID=l.PAYMENTID "
        "WHERE (t.ACCOUNTID=? OR (t.TRANSCODE='Transfer' AND t.TOACCOUNTID=?)) AND "
        "COALESCE(t.STATUS,'')<>'V' AND COALESCE(t.DELETEDTIME,'')='' AND "
        "(p.LOANID IS NULL OR p.LOANID<>?) LIMIT 1",
        {loan.clearingAccountId,loan.clearingAccountId,loan.id}).empty())
        throw std::runtime_error("Unlinked transaction on technical loan account");
}

PaymentReceipt LoanModel::postPayment(Id loanId, const PaymentRequest& request, const PostingWriter& writer)
{
    if (!writer || request.key.empty() || !validDate(request.date) ||
        (request.installmentNo && *request.installmentNo <= 0))
        throw std::invalid_argument("Invalid loan payment request");
    return atomicWrite(m_db,[&] {
        const auto loan = getLoan(loanId);
        validateAccounts(loan);
        if (request.installmentNo && *request.installmentNo > static_cast<Id>(loan.installmentCount))
            throw std::invalid_argument("Installment number exceeds configured plan");
        if (request.date < loan.baseDate)
            throw std::invalid_argument("Payment precedes loan opening date");
        validateTechnicalAccount(loan);
        const auto plan = planClearingPayment(loan.fundingAccountId,loan.clearingAccountId,
                                              outstandingPrincipal(loanId),request.split);
        // A duplicate occurrence is rejected by the schema before invoking the writer.
        m_db.execute("INSERT INTO LOANPAYMENT_V1(LOANID,PAYMENTKEY,KIND,INSTALLMENTNO,PAYMENTDATE,"
            "FUNDINGACCOUNTID,PAYEEID,PRINCIPALCATEGID,INTERESTCATEGID,PRINCIPALMINOR,INTERESTMINOR)"
            " VALUES(?,?,?,?,?,?,?,?,?,?,?)",
            {loanId,request.key,std::string(request.installmentNo?"Scheduled":"Extra"),
             request.installmentNo?SqlValue(*request.installmentNo):SqlValue(std::monostate{}),
             request.date,loan.fundingAccountId,loan.payeeId,loan.principalCategoryId,
             loan.interestCategoryId,request.split.principal,request.split.interest});
        PaymentRecord payment{lastId(m_db),loanId,request,loan.fundingAccountId,loan.payeeId,
                              loan.principalCategoryId,loan.interestCategoryId,false};
        PaymentReceipt receipt{payment.id,plan.remainingPrincipal,{}};
        for (const auto& p : plan.postings)
        {
            const Id id = writer(loan,payment,p);
            if (id <= 0)
                throw std::runtime_error("Loan posting failed");
            m_db.execute("INSERT INTO LOANPAYMENTTRX_V1(PAYMENTID,TRANSID,ROLE) VALUES(?,?,?)",
                         {payment.id,id,std::string(roleName(p.purpose))});
            receipt.transactionIds.push_back(id);
        }
        validateGroup(loan,payment);
        const auto balance = outstandingPrincipal(loanId);
        if (balance != receipt.remainingPrincipal)
            throw std::runtime_error("Unexpected principal after posting");
        return receipt;
    });
}

void LoanModel::validateMutablePayment(const LoanRecord& loan, const PaymentRecord& payment)
{
    // Validate the historical snapshot, not potentially changed loan defaults.
    auto snapshot = loan;
    snapshot.fundingAccountId = payment.fundingAccountId;
    snapshot.payeeId = payment.payeeId;
    snapshot.principalCategoryId = payment.principalCategoryId;
    snapshot.interestCategoryId = payment.interestCategoryId;
    validateAccounts(snapshot);
    validateTechnicalAccount(loan);
    validateGroup(loan,payment);
    // Only plain unreconciled transactions may be edited/voided. Do not lose
    // reconciled, follow-up, or duplicate flags by treating them as unreconciled.
    const auto status = std::string(payment.voided ? "V" : "");
    if (!m_db.query("SELECT t.TRANSID FROM CHECKINGACCOUNT_V1 t "
        "JOIN LOANPAYMENTTRX_V1 l ON l.TRANSID=t.TRANSID "
        "WHERE l.PAYMENTID=? AND COALESCE(t.STATUS,'')<>? LIMIT 1",
        {payment.id,status}).empty())
        throw std::invalid_argument("Loan payment contains a protected transaction status");
}

PaymentReceipt LoanModel::updatePayment(const LoanRecord& loan, const PaymentRecord& payment,
                                        Money availablePrincipal, const PostingUpdater& updater)
{
    const auto plan = planClearingPayment(payment.fundingAccountId,loan.clearingAccountId,
                                          availablePrincipal,payment.request.split);
    const auto links = m_db.query("SELECT ROLE,TRANSID FROM LOANPAYMENTTRX_V1 WHERE PAYMENTID=?",
                                  {payment.id});
    // An edit must not silently add/drop roles, transaction IDs or their metadata.
    if (links.size() != plan.postings.size())
        throw std::invalid_argument("Editing the set of loan posting roles is not supported");
    PaymentReceipt receipt{payment.id,payment.voided?availablePrincipal:plan.remainingPrincipal,{}};
    for (const auto& posting : plan.postings)
    {
        const auto it = std::find_if(links.begin(),links.end(),[&posting](const SqlRow& row) {
            return str(row.at(0)) == roleName(posting.purpose);
        });
        if (it == links.end())
            throw std::invalid_argument("Editing the set of loan posting roles is not supported");
        receipt.transactionIds.push_back(number(it->at(1)));
    }

    m_db.execute("UPDATE LOANPAYMENT_V1 SET PAYMENTDATE=?,PRINCIPALMINOR=?,"
        "INTERESTMINOR=?,STATE=? WHERE PAYMENTID=?",
        {payment.request.date,payment.request.split.principal,payment.request.split.interest,
         std::string(payment.voided?"Voided":"Posted"),payment.id});
    for (std::size_t i=0; i<plan.postings.size(); ++i)
        updater(receipt.transactionIds[i],loan,payment,plan.postings[i]);

    validateGroup(loan,payment);
    if (paymentTransactions(payment.id) != receipt.transactionIds)
        throw std::runtime_error("Loan posting IDs changed during update");
    const auto status = std::string(payment.voided?"V":"");
    if (!m_db.query("SELECT t.TRANSID FROM CHECKINGACCOUNT_V1 t "
        "JOIN LOANPAYMENTTRX_V1 l ON l.TRANSID=t.TRANSID "
        "WHERE l.PAYMENTID=? AND COALESCE(t.STATUS,'')<>? LIMIT 1",
        {payment.id,status}).empty())
        throw std::runtime_error("Loan posting status was not updated");
    validateTechnicalAccount(loan);
    if (outstandingPrincipal(loan.id) != receipt.remainingPrincipal)
        throw std::runtime_error("Unexpected principal after payment update");
    return receipt;
}

PaymentReceipt LoanModel::editPayment(Id paymentId, const std::string& date, PaymentSplit split,
                                      const PostingUpdater& updater)
{
    if (!updater || !validDate(date))
        throw std::invalid_argument("Invalid loan payment edit");
    return atomicWrite(m_db,[&] {
        auto payment = getPayment(paymentId);
        const auto loan = getLoan(payment.loanId);
        if (payment.voided || date < loan.baseDate)
            throw std::invalid_argument("Cannot edit voided payment or date before loan opening");
        validateMutablePayment(loan,payment);
        // Give back the old principal temporarily for validation of its replacement.
        // The existing group has been validated; the sum is <= opening principal.
        const auto available = outstandingPrincipal(loan.id)+payment.request.split.principal;
        payment.request.date = date;
        payment.request.split = split;
        auto receipt = updatePayment(loan,payment,available,updater);
        return receipt;
    });
}

PaymentReceipt LoanModel::setVoided(Id paymentId, bool voided, const PostingUpdater& updater)
{
    if (!updater)
        throw std::invalid_argument("Missing loan posting updater");
    return atomicWrite(m_db,[&] {
        auto payment = getPayment(paymentId);
        const auto loan = getLoan(payment.loanId);
        if (payment.voided == voided)
            throw std::invalid_argument("Loan payment already in requested state");
        validateMutablePayment(loan,payment);
        const auto outstanding = outstandingPrincipal(loan.id);
        const auto available = outstanding+(voided?payment.request.split.principal:0);
        payment.voided = voided;
        // Restoration is subject to the current balance, including other payments
        // posted since the cancellation.
        auto receipt = updatePayment(loan,payment,available,updater);
        return receipt;
    });
}

PaymentReceipt LoanModel::voidPayment(Id paymentId, const PostingUpdater& updater)
{
    return setVoided(paymentId,true,updater);
}

PaymentReceipt LoanModel::restorePayment(Id paymentId, const PostingUpdater& updater)
{
    return setVoided(paymentId,false,updater);
}
}
