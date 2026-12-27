/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "LoanPreviewSession.h"

#include <algorithm>
#include <limits>
#include <iomanip>
#include <locale>
#include <sstream>

namespace mmex::loan
{
namespace
{
Id scalar(LoanDatabase& db, const std::string& sql, const SqlRow& args = {})
{
    return std::get<Id>(db.query(sql,args).at(0).at(0));
}
void script(LoanDatabase& db, const std::string& sql)
{
    // Both scripts contain simple DDL, with no semicolons within literals,
    // comments or trigger bodies. Keep each prepared statement separate.
    std::size_t begin = 0;
    while (true)
    {
        const auto end = sql.find(';',begin);
        if (end == std::string::npos) break;
        db.execute(sql.substr(begin,end-begin+1));
        begin = end+1;
    }
    if (sql.find_first_not_of(" \t\r\n",begin) != std::string::npos)
        throw std::runtime_error("Incomplete preview schema");
}
constexpr const char* fixture = R"SQL(
CREATE TABLE CURRENCYFORMATS_V1(CURRENCYID INTEGER PRIMARY KEY, SCALE INTEGER);
CREATE TABLE ACCOUNTLIST_V1(ACCOUNTID INTEGER PRIMARY KEY, ACCOUNTNAME TEXT UNIQUE,
    ACCOUNTTYPE TEXT, STATUS TEXT, INITIALBAL NUMERIC, CURRENCYID INTEGER);
CREATE TABLE PAYEE_V1(PAYEEID INTEGER PRIMARY KEY, PAYEENAME TEXT);
CREATE TABLE CATEGORY_V1(CATEGID INTEGER PRIMARY KEY, CATEGNAME TEXT);
CREATE TABLE CHECKINGACCOUNT_V1(TRANSID INTEGER PRIMARY KEY, ACCOUNTID INTEGER,
    TOACCOUNTID INTEGER, PAYEEID INTEGER, TRANSCODE TEXT, TRANSAMOUNT NUMERIC,
    TOTRANSAMOUNT NUMERIC, STATUS TEXT, CATEGID INTEGER, TRANSDATE TEXT, DELETEDTIME TEXT);
CREATE TABLE SPLITTRANSACTIONS_V1(SPLITTRANSID INTEGER PRIMARY KEY, TRANSID INTEGER);
INSERT INTO CURRENCYFORMATS_V1 VALUES(1,100);
INSERT INTO ACCOUNTLIST_V1 VALUES(1,'Pinco','Checking','Open',10000,1),
    (2,'Pallino','Checking','Open',10000,1);
INSERT INTO PAYEE_V1 VALUES(1,'Bank A'),(2,'Bank B');
INSERT INTO CATEGORY_V1 VALUES(1,'Loan principal'),(2,'Loan interest'),
    (3,'Mortgage principal'),(4,'Mortgage interest');
)SQL";
}

LoanPreviewSession::LoanPreviewSession(LoanDatabase& db, const std::string& schema)
    : m_db(db), m_model(db)
{
    // Fail closed on any existing database. The dialog owns its own connection.
    const auto databases = db.query("PRAGMA database_list");
    if (databases.size() != 1 || std::get<std::string>(databases[0][1]) != "main" ||
        !std::get<std::string>(databases[0][2]).empty() ||
        scalar(db,"SELECT COUNT(*) FROM sqlite_master") != 0)
        throw std::runtime_error("Loan preview requires an empty in-memory database");
    db.execute("PRAGMA foreign_keys=ON");
    script(db,fixture);
    script(db,schema);
}
Id LoanPreviewSession::create(LoanRecord loan)
{
    m_db.execute("SAVEPOINT preview_create");
    try
    {
        m_db.execute("INSERT INTO ACCOUNTLIST_V1(ACCOUNTNAME,ACCOUNTTYPE,STATUS,INITIALBAL,CURRENCYID)"
                     " VALUES(?,'Loan','Open',0,1)",{std::string("Loan: ")+loan.name});
        loan.clearingAccountId = scalar(m_db,"SELECT last_insert_rowid()");
        loan.currencyId = 1;
        loan.minorScale = 100;
        const auto id = m_model.createLoan(loan);
        m_db.execute("RELEASE preview_create");
        return id;
    }
    catch (...)
    {
        try {
            m_db.execute("ROLLBACK TO preview_create");
            m_db.execute("RELEASE preview_create");
        } catch (...) {
            std::throw_with_nested(LoanRollbackError("Preview rollback failed"));
        }
        throw;
    }
}

PostingWriter LoanPreviewSession::writer()
{
    return [this](const LoanRecord& loan,const PaymentRecord& payment,const Posting& p) {
        const bool transfer = p.type == Posting::Type::Transfer;
        const double amount = static_cast<double>(p.amount)/loan.minorScale;
        const Id category = p.purpose == Posting::Purpose::PrincipalExpense ?
                            payment.principalCategoryId : payment.interestCategoryId;
        m_db.execute("INSERT INTO CHECKINGACCOUNT_V1(ACCOUNTID,TOACCOUNTID,PAYEEID,TRANSCODE,"
                     "TRANSAMOUNT,TOTRANSAMOUNT,STATUS,CATEGID,TRANSDATE) VALUES(?,?,?,?,?,?,'',?,?)",
            {p.accountId, transfer?SqlValue(p.toAccountId):SqlValue(std::monostate{}),
             transfer?Id(-1):payment.payeeId, std::string(transfer?"Transfer":"Withdrawal"),
             amount, transfer?SqlValue(amount):SqlValue(std::monostate{}),
             transfer?SqlValue(std::monostate{}):SqlValue(category),payment.request.date+"T00:00:00"});
        return scalar(m_db,"SELECT last_insert_rowid()");
    };
}

PostingUpdater LoanPreviewSession::updater()
{
    return [this](Id id,const LoanRecord& loan,const PaymentRecord& payment,const Posting& p) {
        const double amount = static_cast<double>(p.amount)/loan.minorScale;
        m_db.execute("UPDATE CHECKINGACCOUNT_V1 SET TRANSAMOUNT=?,TOTRANSAMOUNT=?,"
                     "TRANSDATE=?||substr(TRANSDATE,11),STATUS=? WHERE TRANSID=?",
            {amount,p.type==Posting::Type::Transfer?SqlValue(amount):SqlValue(std::monostate{}),
             payment.request.date,std::string(payment.voided?"V":""),id});
    };
}
PaymentReceipt LoanPreviewSession::post(Id loanId, PaymentRequest request)
{
    request.key = request.installmentNo ? "installment-"+std::to_string(*request.installmentNo) :
        "extra-"+std::to_string(scalar(m_db,"SELECT COALESCE(MAX(PAYMENTID),0)+1 FROM LOANPAYMENT_V1"));
    return m_model.postPayment(loanId,request,writer());
}
PaymentReceipt LoanPreviewSession::edit(Id id,const std::string& date,PaymentSplit split)
{
    return m_model.editPayment(id,date,split,updater());
}
PaymentReceipt LoanPreviewSession::cancel(Id id) { return m_model.voidPayment(id,updater()); }
PaymentReceipt LoanPreviewSession::restore(Id id) { return m_model.restorePayment(id,updater()); }

SqlRows LoanPreviewSession::ledger(Id id)
{
    return m_db.query("SELECT t.TRANSID,substr(t.TRANSDATE,1,10),t.TRANSCODE,a.ACCOUNTNAME,"
        "COALESCE(b.ACCOUNTNAME,c.CATEGNAME,''),CAST(ROUND(t.TRANSAMOUNT*100) AS INTEGER),"
        "COALESCE(t.STATUS,'') FROM CHECKINGACCOUNT_V1 t JOIN LOANPAYMENTTRX_V1 l ON t.TRANSID=l.TRANSID"
        " JOIN LOANPAYMENT_V1 p ON p.PAYMENTID=l.PAYMENTID JOIN ACCOUNTLIST_V1 a ON t.ACCOUNTID=a.ACCOUNTID"
        " LEFT JOIN ACCOUNTLIST_V1 b ON t.TOACCOUNTID=b.ACCOUNTID LEFT JOIN CATEGORY_V1 c ON t.CATEGID=c.CATEGID"
        " WHERE p.LOANID=? ORDER BY t.TRANSID",{id});
}

Money LoanPreviewSession::accountMovement(Id account)
{
    return scalar(m_db,"SELECT COALESCE(SUM(CASE WHEN ACCOUNTID=? THEN -CAST(ROUND(TRANSAMOUNT*100) AS INTEGER)"
        " WHEN TRANSCODE='Transfer' AND TOACCOUNTID=? THEN CAST(ROUND(TOTRANSAMOUNT*100) AS INTEGER) ELSE 0 END),0)"
        " FROM CHECKINGACCOUNT_V1 WHERE COALESCE(STATUS,'')<>'V'",{account,account});
}
Money LoanPreviewSession::expenses(Id loanId)
{
    return scalar(m_db,"SELECT COALESCE(SUM(CAST(ROUND(t.TRANSAMOUNT*100) AS INTEGER)),0)"
        " FROM CHECKINGACCOUNT_V1 t JOIN LOANPAYMENTTRX_V1 l ON l.TRANSID=t.TRANSID"
        " JOIN LOANPAYMENT_V1 p ON p.PAYMENTID=l.PAYMENTID WHERE p.LOANID=?"
        " AND t.TRANSCODE='Withdrawal' AND COALESCE(t.STATUS,'')<>'V'",{loanId});
}

std::string installmentDate(const std::string& firstDue, unsigned number)
{
    if (firstDue.size()!=10 || number==0 || number>1200)
        throw std::invalid_argument("Invalid installment date");
    const int monthIndex = std::stoi(firstDue.substr(0,4))*12 +
        std::stoi(firstDue.substr(5,2))-1+static_cast<int>(number)-1;
    const int year = monthIndex/12, month = monthIndex%12+1;
    constexpr int lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (year<1 || year>9999 || month<1 || month>12)
        throw std::invalid_argument("Installment date out of range");
    const int last = lengths[month-1]+(month==2 && year%4==0 && (year%100!=0 || year%400==0));
    const int day = std::min(last,std::stoi(firstDue.substr(8,2)));
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << std::setfill('0') << std::setw(4) << year << '-' << std::setw(2) << month
      << '-' << std::setw(2) << day;
    return s.str();
}

Money previewParseMoney(std::string value)
{
    // Demo ceiling: EUR 1 billion, safely representable in ordinary journal amounts.
    // Accept decimal dot or comma, but no grouping, signs, or fractional cents.
    Money amount = 0;
    int decimals = -1;
    bool digit = false;
    for (char c : value)
    {
        if ((c=='.' || c==',') && decimals==-1) { decimals=0; continue; }
        if (c<'0' || c>'9' || decimals==2 || amount>100000000000LL)
            throw std::invalid_argument("Enter a nonnegative amount with at most two decimal places");
        amount=amount*10+(c-'0');
        digit=true;
        if (decimals>=0) ++decimals;
    }
    if (!digit || decimals==0) throw std::invalid_argument("Enter an amount");
    if (decimals<0) decimals=0;
    while (decimals++<2) amount*=10;
    if (amount>100000000000LL) throw std::invalid_argument("Amount exceeds preview limit");
    return amount;
}
std::string previewFormatMoney(Money amount)
{
    const auto whole=amount/100, cents=amount%100;
    std::ostringstream s;
    s.imbue(std::locale::classic());
    if (amount<0 && whole==0) s << '-';
    s << whole << '.' << std::setfill('0') << std::setw(2) << (cents<0?-cents:cents);
    return s.str();
}
}
