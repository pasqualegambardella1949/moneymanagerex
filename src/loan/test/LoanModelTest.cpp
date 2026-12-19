/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../LoanModel.h"
#include <sqlite3.h>

#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <type_traits>

using namespace mmex::loan;

namespace
{
void check(bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

std::string readFile(const char* path)
{
    std::ifstream input(path);
    if (!input) throw std::runtime_error("Cannot read schema");
    std::ostringstream s;
    s << input.rdbuf();
    return s.str();
}

class TestDb final : public LoanDatabase
{
public:
    TestDb()
    {
        if (sqlite3_open(":memory:",&db) != SQLITE_OK)
            throw std::runtime_error("Cannot open SQLite fixture");
        script("PRAGMA foreign_keys=ON;");
        script(readFile("src/table/tables_en.sql"));
        script(readFile("src/loan/LoanSchema.sql"));
    }
    ~TestDb() override { sqlite3_close(db); }
    TestDb(const TestDb&) = delete;
    TestDb& operator=(const TestDb&) = delete;
    void script(const std::string& text)
    {
        if (sqlite3_exec(db,text.c_str(),nullptr,nullptr,nullptr)!=SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db));
    }
    SqlRows query(const std::string& sql,const SqlRow& params={}) override
    {
        auto stmt=prepare(sql,params);
        SqlRows rows;
        int rc;
        while ((rc=sqlite3_step(stmt.get()))==SQLITE_ROW)
        {
            SqlRow values;
            for(int i=0;i<sqlite3_column_count(stmt.get());++i)
            {
                switch(sqlite3_column_type(stmt.get(),i))
                {
                case SQLITE_INTEGER: values.emplace_back(static_cast<Id>(sqlite3_column_int64(stmt.get(),i))); break;
                case SQLITE_FLOAT: values.emplace_back(sqlite3_column_double(stmt.get(),i)); break;
                case SQLITE_TEXT: values.emplace_back(std::string(
                    reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(),i)),
                    static_cast<std::size_t>(sqlite3_column_bytes(stmt.get(),i)))); break;
                case SQLITE_NULL: values.emplace_back(std::monostate{}); break;
                default: throw std::runtime_error("Unsupported test column");
                }
            }
            rows.push_back(std::move(values));
        }
        if(rc!=SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
        return rows;
    }
    void execute(const std::string& sql,const SqlRow& params={}) override
    {
        auto stmt=prepare(sql,params);
        if(sqlite3_step(stmt.get())!=SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
    }
    Id scalar(const std::string& sql) { return std::get<Id>(query(sql).at(0).at(0)); }
private:
    sqlite3* db=nullptr;
    using Statement=std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)>;
    Statement prepare(const std::string& sql,const SqlRow& params)
    {
        sqlite3_stmt* raw=nullptr;
        if(sqlite3_prepare_v2(db,sql.c_str(),-1,&raw,nullptr)!=SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db));
        Statement stmt(raw,sqlite3_finalize);
        for(std::size_t i=0;i<params.size();++i)
        {
            int n=static_cast<int>(i+1);
            const int rc=std::visit([&](const auto& v) {
                using T=std::decay_t<decltype(v)>;
                if constexpr(std::is_same_v<T,std::monostate>) return sqlite3_bind_null(raw,n);
                else if constexpr(std::is_same_v<T,Id>) return sqlite3_bind_int64(raw,n,v);
                else if constexpr(std::is_same_v<T,double>) return sqlite3_bind_double(raw,n,v);
                else return sqlite3_bind_text(raw,n,v.c_str(),static_cast<int>(v.size()),SQLITE_TRANSIENT);
            },params[i]);
            if(rc!=SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
        }
        return stmt;
    }
};

struct Fixture
{
    TestDb db;
    LoanModel model{db};
    Id loanId;
    Fixture()
    {
        const auto currency=db.scalar("SELECT CURRENCYID FROM CURRENCYFORMATS_V1 WHERE CURRENCY_SYMBOL='EUR'");
        db.execute("INSERT INTO ACCOUNTLIST_V1(ACCOUNTID,ACCOUNTNAME,ACCOUNTTYPE,STATUS,INITIALBAL,"
                   "FAVORITEACCT,CURRENCYID) VALUES(1,'Bank','Checking','Open',2000,'FALSE',?),"
                   "(2,'Clearing','Loan','Open',0,'FALSE',?)",{currency,currency});
        db.execute("INSERT INTO PAYEE_V1(PAYEENAME,ACTIVE) VALUES('Loan test',1)");
        db.execute("INSERT INTO CATEGORY_V1(CATEGNAME,ACTIVE,PARENTID) VALUES('Loan principal test',1,-1),"
                   "('Loan interest test',1,-1)");
        LoanRecord loan;
        loan.name="Test loan"; loan.fundingAccountId=1; loan.clearingAccountId=2;loan.currencyId=currency;
        loan.payeeId=db.scalar("SELECT PAYEEID FROM PAYEE_V1 WHERE PAYEENAME='Loan test'");
        loan.principalCategoryId=db.scalar("SELECT CATEGID FROM CATEGORY_V1 WHERE CATEGNAME='Loan principal test'");
        loan.interestCategoryId=db.scalar("SELECT CATEGID FROM CATEGORY_V1 WHERE CATEGNAME='Loan interest test'");
        loan.baseDate="2026-01-01";loan.firstDueDate="2026-02-01";loan.openingPrincipal=50000;
        loan.annualNominalPercent=3;loan.remainingMonths=12;
        loanId=model.createLoan(loan);
    }

    PostingWriter writer()
    {
        return [this](const LoanRecord& loan,const PaymentRecord& payment,const Posting& posting) {
            const bool transfer=posting.type==Posting::Type::Transfer;
            const double amount=static_cast<double>(posting.amount)/loan.minorScale;
            const Id category=posting.purpose==Posting::Purpose::PrincipalExpense?
                payment.principalCategoryId:payment.interestCategoryId;
            db.execute("INSERT INTO CHECKINGACCOUNT_V1(ACCOUNTID,TOACCOUNTID,PAYEEID,TRANSCODE,"
                       "TRANSAMOUNT,TOTRANSAMOUNT,STATUS,CATEGID,TRANSDATE) VALUES(?,?,?,?,?,?,'',?,?)",
                {posting.accountId,transfer?SqlValue(posting.toAccountId):SqlValue(std::monostate{}),
                 transfer?Id(-1):payment.payeeId,std::string(transfer?"Transfer":"Withdrawal"),
                 amount,transfer?SqlValue(amount):SqlValue(std::monostate{}),
                 transfer?SqlValue(std::monostate{}):SqlValue(category),payment.request.date+"T00:00:00"});
            return db.scalar("SELECT last_insert_rowid()");
        };
    }
};

template<class Callable>
void rejects(Callable fn)
{
    try { fn(); }
    catch(const std::exception&) { return; }
    throw std::runtime_error("Expected failure");
}

void testPostAndRead()
{
    Fixture f;
    check(f.model.listLoans().size()==1,"Loan creation");
    check(f.model.getLoan(f.loanId).openingPrincipal==50000,"Loan roundtrip");
    const auto receipt=f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{50000,5000}},f.writer());
    check(receipt.remainingPrincipal==0,"Paid principal");
    check(receipt.transactionIds.size()==3,"Three linked postings");
    check(f.model.outstandingPrincipal(f.loanId)==0,"Re-read actual liability");
    check(f.model.listPayments(f.loanId).size()==1,"Payment history");
    check(f.model.paymentTransactions(receipt.paymentId)==receipt.transactionIds,"Payment link roundtrip");
    check(f.db.scalar("SELECT CAST(SUM(TRANSAMOUNT)*100 AS INTEGER) FROM CHECKINGACCOUNT_V1 WHERE TRANSCODE='Withdrawal'")==55000,"All expenses");
    check(f.db.scalar("SELECT COUNT(*) FROM CHECKINGACCOUNT_V1")==3,"Ledger rows");
    f.db.execute("UPDATE CHECKINGACCOUNT_V1 SET TRANSAMOUNT=499 WHERE TRANSID=?",{receipt.transactionIds[2]});
    rejects([&]{f.model.outstandingPrincipal(f.loanId);});
}

void testAtomicityAndDuplicates()
{
    Fixture f;
    auto writer=f.writer();
    unsigned calls=0;
    rejects([&]{f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{20000,1000}},
        [&](const LoanRecord& l,const PaymentRecord& p,const Posting& row) {
            auto id=writer(l,p,row);
            if(++calls==2) throw std::runtime_error("Injected failure");
            return id;
        });});
    check(calls==2,"Failure after second ledger write");
    check(f.db.scalar("SELECT COUNT(*) FROM CHECKINGACCOUNT_V1")==0,"Atomic ledger rollback");
    check(f.db.scalar("SELECT COUNT(*) FROM LOANPAYMENT_V1")==0,"Atomic payment rollback");
    check(f.db.scalar("SELECT COUNT(*) FROM LOANPAYMENTTRX_V1")==0,"Atomic links rollback");
    check(f.model.outstandingPrincipal(f.loanId)==50000,"No debt change after failed write");

    const PaymentRequest request{"scheduled:1",1,"2026-02-01",{20000,1000}};
    f.model.postPayment(f.loanId,request,writer);
    calls=0;
    rejects([&]{f.model.postPayment(f.loanId,request,[&](const auto& l,const auto& p,const auto& row){
        ++calls;return writer(l,p,row);
    });});
    check(calls==0,"Duplicate rejected before ledger write");
    check(f.db.scalar("SELECT COUNT(*) FROM CHECKINGACCOUNT_V1")==3,"No duplicate transactions");
    check(f.model.outstandingPrincipal(f.loanId)==30000,"Partial principal");
    rejects([&]{f.model.postPayment(f.loanId,{"bad-date",2,"2026-02-30",{1,1}},writer);});
    rejects([&]{f.model.postPayment(f.loanId,{"too-much",2,"2026-03-01",{30001,1}},writer);});
}

void testTechnicalAccountProtection()
{
    Fixture f;
    f.db.execute("INSERT INTO CHECKINGACCOUNT_V1(ACCOUNTID,PAYEEID,TRANSCODE,TRANSAMOUNT,STATUS)"
                 " VALUES(2,-1,'Deposit',10,'')");
    rejects([&]{f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{50000,5000}},f.writer());});
    check(f.db.scalar("SELECT COUNT(*) FROM CHECKINGACCOUNT_V1")==1,"Existing entry untouched");
    check(f.db.scalar("SELECT COUNT(*) FROM LOANPAYMENT_V1")==0,"No inconsistent payment");
}
}

int main()
{
    try {
        testPostAndRead();
        testAtomicityAndDuplicates();
        testTechnicalAccountProtection();
        std::cout<<"PASS: native SQLite C++ loan-model integration tests (3 scenario suites)\n";
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"FAIL: "<<e.what()<<'\n';
        return 1;
    }
}
