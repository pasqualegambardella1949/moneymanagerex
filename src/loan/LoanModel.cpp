/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "LoanModel.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace mmex::loan
{
namespace
{
constexpr auto loanColumns =
    "LOANID,NAME,CLEARINGACCOUNTID,FUNDINGACCOUNTID,CURRENCYID,MINORSCALE,"
    "PAYEEID,PRINCIPALCATEGID,INTERESTCATEGID,BASEDATE,OPENINGPRINCIPALMINOR,"
    "ANNUALNOMINALPERCENT,REMAININGMONTHS,FIRSTDUEDATE";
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
class Savepoint
{
public:
    explicit Savepoint(LoanDatabase& db) : m_db(db)
    {
        m_db.execute("SAVEPOINT mmex_loan_write");
    }
    Savepoint(const Savepoint&) = delete;
    Savepoint& operator=(const Savepoint&) = delete;
    ~Savepoint()
    {
        if (!m_released)
        {
            // Do not release if rollback failed: release could commit incomplete data.
            try {
                m_db.execute("ROLLBACK TO mmex_loan_write");
                m_db.execute("RELEASE mmex_loan_write");
            } catch (...) {
                // A failed rollback is a connection-level error; caller must stop using it.
            }
        }
    }
    void commit()
    {
        m_db.execute("RELEASE mmex_loan_write");
        m_released = true;
    }
private:
    LoanDatabase& m_db;
    bool m_released = false;
};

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
        static_cast<unsigned>(number(row.at(12))), str(row.at(13))};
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
    frenchSchedule(loan.openingPrincipal, loan.annualNominalPercent, loan.remainingMonths);
    Savepoint transaction(m_db);
    validateAccounts(loan);
    if (!m_db.query("SELECT TRANSID FROM CHECKINGACCOUNT_V1 WHERE ACCOUNTID=? OR TOACCOUNTID=? LIMIT 1",
                   {loan.clearingAccountId, loan.clearingAccountId}).empty())
        throw std::invalid_argument("New clearing account must have no existing transactions");
    m_db.execute("INSERT INTO LOAN_V1(NAME,CLEARINGACCOUNTID,FUNDINGACCOUNTID,CURRENCYID,MINORSCALE,"
          "PAYEEID,PRINCIPALCATEGID,INTERESTCATEGID,BASEDATE,OPENINGPRINCIPALMINOR,"
          "ANNUALNOMINALPERCENT,REMAININGMONTHS,FIRSTDUEDATE) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)",
          {loan.name,loan.clearingAccountId,loan.fundingAccountId,loan.currencyId,loan.minorScale,
           loan.payeeId,loan.principalCategoryId,loan.interestCategoryId,loan.baseDate,
           loan.openingPrincipal,loan.annualNominalPercent,static_cast<Id>(loan.remainingMonths),loan.firstDueDate});
    const Id id = lastId(m_db);
    transaction.commit();
    return id;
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
            if (!m_db.query("SELECT SPLITTRANSID FROM SPLITTRANSACTIONS_V1 WHERE TRANSID=? LIMIT 1",
                            {number(row[1])}).empty())
                throw std::runtime_error("Unexpected split on a loan posting");
        }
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

PaymentReceipt LoanModel::postPayment(Id loanId, const PaymentRequest& request, const PostingWriter& writer)
{
    if (!writer || request.key.empty() || !validDate(request.date) ||
        (request.installmentNo && *request.installmentNo <= 0))
        throw std::invalid_argument("Invalid loan payment request");
    Savepoint transaction(m_db);
    const auto loan = getLoan(loanId);
    validateAccounts(loan);
    if (request.date < loan.baseDate)
        throw std::invalid_argument("Payment precedes loan opening date");
    // A duplicate occurrence is rejected by the schema before invoking the writer.
    if (!m_db.query(
        "SELECT t.TRANSID FROM CHECKINGACCOUNT_V1 t "
        "LEFT JOIN LOANPAYMENTTRX_V1 l ON l.TRANSID=t.TRANSID "
        "LEFT JOIN LOANPAYMENT_V1 p ON p.PAYMENTID=l.PAYMENTID "
        "WHERE (t.ACCOUNTID=? OR t.TOACCOUNTID=?) AND "
        "COALESCE(t.STATUS,'')<>'V' AND COALESCE(t.DELETEDTIME,'')='' AND "
        "(p.LOANID IS NULL OR p.LOANID<>?) LIMIT 1",
        {loan.clearingAccountId,loan.clearingAccountId,loanId}).empty())
        throw std::runtime_error("Unlinked transaction on technical loan account");
    const auto plan = planClearingPayment(loan.fundingAccountId,loan.clearingAccountId,
                                          outstandingPrincipal(loanId),request.split);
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
    transaction.commit();
    return receipt;
}
}
