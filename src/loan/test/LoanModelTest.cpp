/*
 * Money Manager Ex
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../LoanModel.h"
#include "../LoanPreviewSession.h"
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
    explicit TestDb(bool setup = true)
    {
        if (sqlite3_open(":memory:",&db) != SQLITE_OK)
            throw std::runtime_error("Cannot open SQLite fixture");
        script("PRAGMA foreign_keys=ON;");
        if (setup) {
            script(readFile("src/table/tables_en.sql"));
            script(readFile("src/loan/LoanSchema.sql"));
        }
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
        if(failRollback && sql=="ROLLBACK TO mmex_loan_write")
        {
            rollbackFailed=true;
            throw std::runtime_error("Injected connection-level rollback failure");
        }
        if(rollbackFailed && sql=="RELEASE mmex_loan_write")
            releasedAfterFailure=true;
        auto stmt=prepare(sql,params);
        if(sqlite3_step(stmt.get())!=SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
    }
    Id scalar(const std::string& sql) { return std::get<Id>(query(sql).at(0).at(0)); }
    bool failRollback=false;
    bool rollbackFailed=false;
    bool releasedAfterFailure=false;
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
        loan.annualNominalPercent=3;loan.installmentCount=12;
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

    PostingUpdater updater()
    {
        return [this](Id id,const LoanRecord& loan,const PaymentRecord& payment,const Posting& posting) {
            const bool transfer=posting.type==Posting::Type::Transfer;
            const double amount=static_cast<double>(posting.amount)/loan.minorScale;
            db.execute("UPDATE CHECKINGACCOUNT_V1 SET TRANSAMOUNT=?,TOTRANSAMOUNT=?,"
                       "TRANSDATE=?||substr(TRANSDATE,11),STATUS=? WHERE TRANSID=?",
                {amount,transfer?SqlValue(amount):SqlValue(std::monostate{}),
                 payment.request.date,std::string(payment.voided?"V":""),id});
        };
    }

    // Include payment details and ledger/link rows so rollback assertions cover
    // status, date, original IDs, amounts and unrelated transaction metadata.
    SqlRows snapshot()
    {
        auto result=db.query("SELECT * FROM LOANPAYMENT_V1 ORDER BY PAYMENTID");
        for(const auto& row:db.query("SELECT * FROM LOANPAYMENTTRX_V1 ORDER BY PAYMENTTRXID"))
            result.push_back(row);
        for(const auto& row:db.query("SELECT * FROM CHECKINGACCOUNT_V1 ORDER BY TRANSID"))
            result.push_back(row);
        return result;
    }

    Money expenses()
    {
        return db.scalar("SELECT CAST(ROUND(COALESCE(SUM(TRANSAMOUNT),0)*100) AS INTEGER)"
                         " FROM CHECKINGACCOUNT_V1 WHERE TRANSCODE='Withdrawal'"
                         " AND COALESCE(STATUS,'')<>'V' AND COALESCE(DELETEDTIME,'')=''");
    }

    Money clearingFlow()
    {
        return db.scalar("SELECT CAST(ROUND(COALESCE(SUM(CASE WHEN ACCOUNTID=2 THEN -TRANSAMOUNT "
                         "WHEN TRANSCODE='Transfer' AND TOACCOUNTID=2 THEN TOTRANSAMOUNT ELSE 0 END),0)*100)"
                         " AS INTEGER) FROM CHECKINGACCOUNT_V1"
                         " WHERE COALESCE(STATUS,'')<>'V' AND COALESCE(DELETEDTIME,'')=''");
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

void testEditPayment()
{
    Fixture f;
    f.db.execute("INSERT INTO CHECKINGACCOUNT_V1(ACCOUNTID,PAYEEID,TRANSCODE,TRANSAMOUNT,"
                 "STATUS,TRANSDATE,NOTES) VALUES(1,-1,'Withdrawal',10,'R','2026-01-15T00:00:00','Ordinary')");
    const auto unrelated=f.db.query("SELECT * FROM CHECKINGACCOUNT_V1");
    const auto first=f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{20000,1000}},f.writer());
    const auto second=f.model.postPayment(f.loanId,{"scheduled:2",2,"2026-03-01",{10000,500}},f.writer());
    f.db.execute("UPDATE CHECKINGACCOUNT_V1 SET NOTES='Preserve me',TRANSDATE='2026-02-01T12:34:56' "
                 "WHERE TRANSID=?",{first.transactionIds[0]});
    const auto later=f.model.getPayment(second.paymentId);
    auto receipt=f.model.editPayment(first.paymentId,"2026-02-03",{25000,1250},f.updater());
    check(receipt.transactionIds==first.transactionIds,"Edit preserves transaction IDs");
    check(receipt.remainingPrincipal==15000,"Edit replaces, not adds, the old principal");
    check(f.model.outstandingPrincipal(f.loanId)==15000,"Residual after edit");
    check(f.expenses()==37750,"Updated expenses including unrelated transaction");
    check(f.clearingFlow()==0,"Edited clearing balance remains zero");
    auto updated=f.model.getPayment(first.paymentId);
    check(updated.request.key=="scheduled:1" && updated.request.installmentNo==1,"Stable occurrence");
    check(updated.request.date=="2026-02-03" && updated.request.split.interest==1250,"Updated metadata");
    check(f.model.getPayment(second.paymentId).request.split.principal==later.request.split.principal,
          "Other payment untouched");
    check(f.db.query("SELECT NOTES,TRANSDATE FROM CHECKINGACCOUNT_V1 WHERE TRANSID=?",
                     {first.transactionIds[0]})==SqlRows{{std::string("Preserve me"),std::string("2026-02-03T12:34:56")}},
          "Notes and original time preserved");
    check(f.db.query("SELECT * FROM CHECKINGACCOUNT_V1 WHERE NOTES='Ordinary'")==unrelated,
          "Ordinary transactions unchanged");
    for (auto id:receipt.transactionIds)
        check(f.model.paymentForTransaction(id)==receipt.paymentId,"Reverse group lookup");
    check(!f.model.paymentForTransaction(f.db.scalar("SELECT TRANSID FROM CHECKINGACCOUNT_V1 WHERE NOTES='Ordinary'")),
          "Ordinary transaction has no loan group");

    const auto snapshot=f.snapshot();
    rejects([&]{f.model.editPayment(first.paymentId,"2026-02-03",{40001,1250},f.updater());});
    rejects([&]{f.model.editPayment(first.paymentId,"2025-12-31",{25000,1250},f.updater());});
    rejects([&]{f.model.editPayment(first.paymentId,"2026-02-30",{25000,1250},f.updater());});
    rejects([&]{f.model.editPayment(first.paymentId,"2026-02-03",{25000,0},f.updater());});
    check(f.snapshot()==snapshot,"Rejected edits do not change metadata or ledger");
}

void testVoidRestore()
{
    Fixture f;
    const auto receipt=f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{50000,5000}},f.writer());
    auto cancelled=f.model.voidPayment(receipt.paymentId,f.updater());
    check(cancelled.remainingPrincipal==50000,"Cancellation restores unpaid loan");
    check(cancelled.transactionIds==receipt.transactionIds,"Cancellation preserves links");
    check(f.model.getPayment(receipt.paymentId).voided,"Voided payment state");
    check(f.db.scalar("SELECT COUNT(*) FROM CHECKINGACCOUNT_V1 WHERE STATUS='V'")==3,"All postings voided");
    check(f.expenses()==0 && f.clearingFlow()==0,"Voided payment does not enter expenses or clearing balance");
    check(f.model.outstandingPrincipal(f.loanId)==50000,"Cancelled principal excluded");
    const auto snapshot=f.snapshot();
    rejects([&]{f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{50000,5000}},f.writer());});
    rejects([&]{f.model.voidPayment(receipt.paymentId,f.updater());});
    rejects([&]{f.model.editPayment(receipt.paymentId,"2026-02-02",{10000,1000},f.updater());});
    check(f.snapshot()==snapshot,"Voided occurrence cannot be duplicated or edited");
    const auto extra=f.model.postPayment(f.loanId,{"extra:1",std::nullopt,"2026-02-02",{10000,0}},f.writer());
    const auto afterExtra=f.snapshot();
    unsigned calls=0;
    rejects([&]{f.model.restorePayment(receipt.paymentId,[&](Id,const auto&,const auto&,const auto&){++calls;});});
    check(calls==0 && f.snapshot()==afterExtra,"Overpaying restore rejected before ledger modification");
    f.model.voidPayment(extra.paymentId,f.updater());
    const auto restored=f.model.restorePayment(receipt.paymentId,f.updater());
    check(restored.remainingPrincipal==0 && restored.transactionIds==receipt.transactionIds,
          "Restore original payment and IDs");
    check(!f.model.getPayment(receipt.paymentId).voided && f.expenses()==55000 && f.clearingFlow()==0,
          "Restored payment enters expenses");
    rejects([&]{f.model.restorePayment(receipt.paymentId,f.updater());});
}

void testLifecycleRollback()
{
    Fixture f;
    const auto receipt=f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{20000,1000}},f.writer());
    auto updater=f.updater();
    unsigned calls=0;
    PostingUpdater fail=[&](Id id,const auto& l,const auto& p,const auto& row) {
        updater(id,l,p,row);
        if(++calls==2) throw std::runtime_error("Injected update failure");
    };
    auto snapshot=f.snapshot();
    rejects([&]{f.model.editPayment(receipt.paymentId,"2026-02-02",{30000,2000},fail);});
    check(calls==2 && f.snapshot()==snapshot,"Edit rollback restores all rows");
    calls=0;
    rejects([&]{f.model.voidPayment(receipt.paymentId,fail);});
    check(calls==2 && f.snapshot()==snapshot,"Cancellation rollback restores all rows");
    f.model.voidPayment(receipt.paymentId,updater);
    snapshot=f.snapshot();
    calls=0;
    rejects([&]{f.model.restorePayment(receipt.paymentId,fail);});
    check(calls==2 && f.snapshot()==snapshot,"Restore rollback restores all rows");
    // A callback that silently does nothing is also caught by post-validation.
    rejects([&]{f.model.restorePayment(receipt.paymentId,[](Id,const auto&,const auto&,const auto&){});});
    check(f.snapshot()==snapshot,"Silent callback failure rolled back");
    check(f.model.outstandingPrincipal(f.loanId)==50000,"Rollback leaves debt unchanged");
}

void testLifecycleProtection()
{
    Fixture f;
    const auto receipt=f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{20000,1000}},f.writer());
    unsigned calls=0;
    PostingUpdater forbid=[&](Id,const auto&,const auto&,const auto&){++calls;};
    for (const auto* status:{"R","F","D","V"})
    {
        f.db.execute("UPDATE CHECKINGACCOUNT_V1 SET STATUS=? WHERE TRANSID=?",
                     {std::string(status),receipt.transactionIds[1]});
        const auto snapshot=f.snapshot();
        rejects([&]{f.model.editPayment(receipt.paymentId,"2026-02-02",{30000,2000},forbid);});
        rejects([&]{f.model.voidPayment(receipt.paymentId,forbid);});
        check(calls==0 && f.snapshot()==snapshot,"Protected or partially voided group cannot change");
    }
    f.db.execute("UPDATE CHECKINGACCOUNT_V1 SET STATUS='' WHERE TRANSID=?",{receipt.transactionIds[1]});
    f.db.execute("INSERT INTO CHECKINGACCOUNT_V1(ACCOUNTID,PAYEEID,TRANSCODE,TRANSAMOUNT,STATUS)"
                 " VALUES(2,-1,'Deposit',10,'')");
    const auto snapshot=f.snapshot();
    rejects([&]{f.model.voidPayment(receipt.paymentId,forbid);});
    check(calls==0 && f.snapshot()==snapshot,"Unlinked technical movements prevent cancellation");
}

void testSingleComponentPayments()
{
    Fixture f;
    const auto interest=f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{0,5000}},f.writer());
    check(interest.transactionIds.size()==1,"Interest-only posting");
    const auto edited=f.model.editPayment(interest.paymentId,"2026-02-02",{0,2500},f.updater());
    check(edited.remainingPrincipal==50000 && f.expenses()==2500,"Interest-only edit");
    f.model.voidPayment(interest.paymentId,f.updater());
    f.model.restorePayment(interest.paymentId,f.updater());
    check(f.expenses()==2500,"Interest-only restore");
    const auto principal=f.model.postPayment(f.loanId,{"extra:1",std::nullopt,"2026-02-03",{20000,0}},f.writer());
    check(principal.transactionIds.size()==2,"Principal-only posting");
    f.model.editPayment(principal.paymentId,"2026-02-04",{10000,0},f.updater());
    check(f.model.outstandingPrincipal(f.loanId)==40000 && f.expenses()==12500,"Principal-only edit");
    f.model.voidPayment(principal.paymentId,f.updater());
    f.model.restorePayment(principal.paymentId,f.updater());
    check(f.model.outstandingPrincipal(f.loanId)==40000 && f.clearingFlow()==0,"Principal-only restore");
    const auto snapshot=f.snapshot();
    rejects([&]{f.model.editPayment(interest.paymentId,"2026-02-02",{10000,0},f.updater());});
    check(f.snapshot()==snapshot,"Role-changing edit rejected");
}

void testRollbackFailureIsReported()
{
    Fixture f;
    const auto receipt=f.model.postPayment(f.loanId,{"scheduled:1",1,"2026-02-01",{20000,1000}},f.writer());
    const auto snapshot=f.snapshot();
    f.db.failRollback=true;
    bool reported=false;
    auto updater=f.updater();
    try {
        f.model.voidPayment(receipt.paymentId,[&](Id id,const auto& l,const auto& p,const auto& row) {
            updater(id,l,p,row);
            throw std::runtime_error("Injected posting error");
        });
    } catch (const LoanRollbackError&) {
        reported=true;
    }
    check(reported && f.db.rollbackFailed,"Connection-level rollback failure reported");
    check(!f.db.releasedAfterFailure,"Failed rollback must not release and possibly commit");
    // Test fixture recovery only: the production caller must close/recover the
    // connection and must not resume writing after this distinct error.
    f.db.script("ROLLBACK");
    check(f.snapshot()==snapshot,"Connection recovery rolls back partial update");
}
void testPreviewSession()
{
    const auto schema=readFile("src/loan/LoanSchema.sql");
    TestDb db(false);
    LoanPreviewSession demo(db,schema);
    check(demo.model().listLoans().empty(),"Preview starts empty");
    LoanRecord l;
    l.name="Home"; l.fundingAccountId=1; l.payeeId=1;
    l.principalCategoryId=3; l.interestCategoryId=4;
    l.baseDate="2026-01-31"; l.firstDueDate="2026-02-28";
    l.openingPrincipal=50000; l.annualNominalPercent=4; l.installmentCount=1;
    auto invalid=l; invalid.name="Invalid"; invalid.baseDate="invalid";
    rejects([&]{demo.create(invalid);});
    check(db.scalar("SELECT COUNT(*) FROM ACCOUNTLIST_V1")==2,"Failed creation rolls back account");
    const auto id=demo.create(l);
    const auto loan=demo.model().getLoan(id);
    check(demo.model().outstandingPrincipal(id)==50000,"Opening liability");
    check(demo.accountMovement(loan.clearingAccountId)==0,"Opening clearing balance");
    check(demo.expenses(id)==0 && demo.ledger(id).empty(),"Opening liability is not expense");
    const auto receipt=demo.post(id,{"",1,"2026-02-28",{50000,5000}});
    check(receipt.transactionIds.size()==3 && demo.ledger(id).size()==3,"Three actual fixture rows");
    check(receipt.remainingPrincipal==0 && demo.expenses(id)==55000,"Payment and expenses");
    check(demo.accountMovement(1)==-55000 && demo.accountMovement(loan.clearingAccountId)==0,
          "Bank and clearing movements");
    rejects([&]{demo.post(id,{"",1,"2026-02-28",{0,100}});});
    demo.cancel(receipt.paymentId);
    check(demo.model().outstandingPrincipal(id)==50000 && demo.expenses(id)==0 &&
          demo.accountMovement(1)==0 && demo.ledger(id).size()==3,"Void preserves rows and reverses effects");
    demo.restore(receipt.paymentId);
    check(demo.model().outstandingPrincipal(id)==0 && demo.expenses(id)==55000,
          "Restore reverses void");
    const auto edit=demo.edit(receipt.paymentId,"2026-03-01",{40000,4000});
    check(edit.transactionIds==receipt.transactionIds && edit.remainingPrincipal==10000 &&
          demo.expenses(id)==44000 && demo.accountMovement(1)==-44000,"Edit preserves IDs");
    check(demo.post(id,{"",std::nullopt,"2026-03-02",{10000,0}}).remainingPrincipal==0,
          "Extra principal pays off");
    check(demo.expenses(id)==54000 && demo.accountMovement(loan.clearingAccountId)==0,
          "Extra payment clearing and expenses");
    auto second=l; second.name="Car"; second.fundingAccountId=2;
    const auto other=demo.create(second);
    check(demo.ledger(other).empty() && demo.expenses(other)==0 && demo.accountMovement(2)==0,
          "Separate loan and bank");
    rejects([&]{ LoanPreviewSession forbidden(db,schema); });
    check(demo.model().listLoans().size()==2,"Preview rejects nonempty database");
    check(installmentDate("2028-01-31",2)=="2028-02-29" &&
          installmentDate("2028-01-31",3)=="2028-03-31","Date clamps to month length");
    check(previewParseMoney("550,01")==55001 && previewParseMoney("0.5")==50 &&
          previewParseMoney("500")==50000 && previewFormatMoney(-25)=="-0.25",
          "Exact preview input and output");
    rejects([&]{previewParseMoney("1.234");});
    rejects([&]{previewParseMoney("1,000.00");});
}

void testPaymentScheduleIntegration()
{
    const auto schema=readFile("src/loan/LoanSchema.sql");
    TestDb db(false);
    LoanPreviewSession demo(db,schema);
    LoanRecord l;
    l.name="Weekly"; l.fundingAccountId=1; l.payeeId=1;
    l.principalCategoryId=1; l.interestCategoryId=2;
    l.baseDate="2027-01-01"; l.firstDueDate="2027-01-08";
    l.openingPrincipal=1000000; l.annualNominalPercent=6; l.installmentCount=12;
    l.paymentSchedule.kind=ScheduleKind::EveryWeeks;
    const auto id=demo.create(l);
    const auto stored=demo.model().getLoan(id);
    check(stored.installmentCount==12 && stored.paymentSchedule.kind==ScheduleKind::EveryWeeks,
          "Installment count and recurrence round-trip independently");
    const auto plan=buildLoanPlan(stored);
    check(plan.size()==12 && plan[1].dueDate=="2027-01-15" && plan.back().dueDate=="2027-03-26",
          "Persisted weekly recurrence drives forecast");
    check(demo.model().outstandingPrincipal(id)==1000000 && demo.ledger(id).empty(),
          "Forecast does not post payments");
    const auto& first=plan.front();
    const auto receipt=demo.post(id,{"",1,first.dueDate,first.amounts.split});
    check(receipt.transactionIds.size()==3 && demo.accountMovement(stored.clearingAccountId)==0 &&
          demo.expenses(id)==first.amounts.payment,"Weekly installment uses original clearing workflow");
    rejects([&]{demo.post(id,{"",1,first.dueDate,first.amounts.split});});
    rejects([&]{demo.post(id,{"",13,"2027-04-02",{100,0}});});
    demo.cancel(receipt.paymentId);
    check(demo.model().outstandingPrincipal(id)==1000000 && demo.expenses(id)==0,"Weekly void");
    demo.restore(receipt.paymentId);
    check(demo.model().outstandingPrincipal(id)==first.amounts.remainingPrincipal,"Weekly restore");
    const auto edited=demo.edit(receipt.paymentId,"2027-01-09",{first.amounts.split.principal,first.amounts.split.interest+1});
    check(edited.transactionIds==receipt.transactionIds && demo.expenses(id)==first.amounts.payment+1,"Weekly edit keeps IDs");
    const auto unchanged=buildLoanPlan(demo.model().getLoan(id));
    check(unchanged[0].dueDate==first.dueDate && unchanged[0].amounts.payment==first.amounts.payment,
          "Actual payment edits do not rewrite forecast");
    auto other=l; other.name="Custom"; other.installmentCount=3;
    other.paymentSchedule.kind=ScheduleKind::CustomDates;
    other.paymentSchedule.interestBasis=InterestBasis::Actual365;
    other.paymentSchedule.customDates="2027-01-08\n2027-02-28\n2027-04-15";
    const auto custom=demo.create(other);
    check(buildLoanPlan(demo.model().getLoan(custom)).back().dueDate=="2027-04-15","Custom dates persisted");
    other.name="Invalid schedule"; other.installmentCount=4;
    rejects([&]{demo.create(other);});
    check(demo.model().listLoans().size()==2 && db.scalar("SELECT COUNT(*) FROM ACCOUNTLIST_V1")==4,
          "Invalid schedule cannot create a loan or orphan clearing account");
}

void testRevisedForecastIntegration()
{
    const auto schema=readFile("src/loan/LoanSchema.sql");
    TestDb db(false);
    LoanPreviewSession demo(db,schema);
    LoanRecord l;
    l.name="Revised monthly"; l.fundingAccountId=1; l.payeeId=1;
    l.principalCategoryId=1; l.interestCategoryId=2;
    l.baseDate="2026-12-28"; l.firstDueDate="2027-01-28";
    l.openingPrincipal=1000000; l.annualNominalPercent=6; l.installmentCount=12;
    const auto id=demo.create(l);
    const auto stored=demo.model().getLoan(id);
    const auto original=buildLoanPlan(stored);
    auto forecast=[&](ForecastPolicy policy=ForecastPolicy::KeepEndDate){
        return buildRevisedForecast(demo.model().getLoan(id),demo.model().listPayments(id),policy);
    };
    const auto first=demo.post(id,{"",1,original[0].dueDate,original[0].amounts.split});
    check(first.remainingPrincipal==918934 && first.transactionIds.size()==3,"First monthly posting");
    const auto extra=demo.post(id,{"",std::nullopt,"2027-02-15",{100000,0}});
    check(extra.remainingPrincipal==818934 && extra.transactionIds.size()==2,"Partial extra principal posting");
    check(demo.expenses(id)==186066 && demo.accountMovement(1)==-186066 &&
          demo.accountMovement(stored.clearingAccountId)==0,"Extra payment clearing and exact expenses");
    const auto ledger=demo.ledger(id);
    const auto links=db.query("SELECT * FROM LOANPAYMENTTRX_V1 ORDER BY PAYMENTTRXID");
    const auto history=db.query("SELECT * FROM LOANPAYMENT_V1 ORDER BY PAYMENTID");
    const auto contract=db.query("SELECT * FROM LOAN_V1");
    const auto reduced=forecast(); const auto shorter=forecast(ForecastPolicy::KeepPayment);
    check(reduced.actualPrincipal==demo.model().outstandingPrincipal(id) && reduced.rows.size()==11 &&
        reduced.rows.back().amounts.remainingPrincipal==0,"Revised forecast matches actual debt");
    check(shorter.rows.size()<reduced.rows.size(),"Shortened forecast");
    const auto manual=editForecast(reduced,2,{70000,2000},true,stored.annualNominalPercent,
        stored.paymentSchedule,ForecastPolicy::KeepEndDate);
    check(manual.rows.front().amounts.payment==72000 && manual.actualPrincipal==818934,"Manual revision is forecast only");
    check(demo.ledger(id)==ledger && db.query("SELECT * FROM LOANPAYMENTTRX_V1 ORDER BY PAYMENTTRXID")==links &&
          db.query("SELECT * FROM LOANPAYMENT_V1 ORDER BY PAYMENTID")==history && db.query("SELECT * FROM LOAN_V1")==contract,
          "Recalculation, edit and reset do not change actual rows or contract");
    const auto payoff=demo.post(id,{"",std::nullopt,"2027-02-20",{818934,1000}});
    check(payoff.remainingPrincipal==0 && payoff.transactionIds.size()==3 && forecast().rows.empty(),"Payoff cancels every future occurrence");
    check(demo.expenses(id)==1006000 && demo.accountMovement(1)==-1006000 &&
          demo.accountMovement(stored.clearingAccountId)==0,"Payoff exact account flows");
    const auto voided=demo.cancel(payoff.paymentId);
    check(voided.transactionIds==payoff.transactionIds && forecast().actualPrincipal==818934 &&
        forecast().rows.size()==11,"Void payoff reopens remaining forecast, keeping transaction IDs");
    const auto restored=demo.restore(payoff.paymentId);
    check(restored.transactionIds==payoff.transactionIds && forecast().rows.empty() &&
        demo.model().paymentTransactions(first.paymentId)==first.transactionIds,"Restore payoff retains all original IDs");
    check(db.query("SELECT * FROM LOAN_V1")==contract && buildLoanPlan(demo.model().getLoan(id))[0].amounts.payment==86066,
        "Original contract stays unchanged through lifecycle");
}

void testSemiannualExtraRegression()
{
    TestDb db(false);
    LoanPreviewSession demo(db,readFile("src/loan/LoanSchema.sql"));
    LoanRecord l;
    l.name="Semiannual regression"; l.fundingAccountId=1; l.payeeId=1;
    l.principalCategoryId=1; l.interestCategoryId=2;
    l.baseDate="2026-12-28"; l.firstDueDate="2027-01-28";
    l.openingPrincipal=1000000; l.annualNominalPercent=6; l.installmentCount=2;
    l.paymentSchedule.interval=6;
    const auto id=demo.create(l);
    const auto stored=demo.model().getLoan(id);
    const auto original=buildLoanPlan(stored);
    const auto first=demo.post(id,{"",1,original[0].dueDate,original[0].amounts.split});
    check(first.remainingPrincipal==507389,"Build 25 semiannual first installment");
    const auto edited=demo.edit(first.paymentId,"2027-01-28",{500000,31000});
    check(edited.transactionIds==first.transactionIds && edited.remainingPrincipal==500000,"Build 25 semiannual edited installment");
    demo.cancel(first.paymentId); demo.restore(first.paymentId);
    check(demo.expenses(id)==531000 && demo.ledger(id).size()==3,"Restore original group before extra");
    const auto extra=demo.post(id,{"",std::nullopt,"2027-03-15",{100000,0}});
    check(extra.remainingPrincipal==400000 && extra.transactionIds.size()==2 && demo.ledger(id).size()==5,
        "Original reported extra-payment scenario succeeds on native SQLite");
    check(demo.accountMovement(1)==-631000 && demo.expenses(id)==631000 && demo.accountMovement(stored.clearingAccountId)==0,
        "No regression in extra-payment cash flows");
    const auto revised=buildRevisedForecast(stored,demo.model().listPayments(id));
    check(revised.rows.size()==1 && revised.rows[0].amounts.number==2 && revised.rows[0].amounts.payment==412000,
        "Semestral remaining payment recalculated to actual debt plus nominal interest");
    check(demo.model().paymentTransactions(first.paymentId)==first.transactionIds,"Extra does not change original IDs");
}


}

int main()
{
    try {
        testPostAndRead();
        testAtomicityAndDuplicates();
        testTechnicalAccountProtection();
        testEditPayment();
        testVoidRestore();
        testLifecycleRollback();
        testLifecycleProtection();
        testSingleComponentPayments();
        testRollbackFailureIsReported();
        testPreviewSession();
        testPaymentScheduleIntegration();
        testRevisedForecastIntegration();
        testSemiannualExtraRegression();
        std::cout<<"PASS: native SQLite C++ loan-model integration tests (13 scenario suites)\n";
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"FAIL: "<<e.what()<<'\n';
        return 1;
    }
}
