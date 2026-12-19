# SPDX-License-Identifier: GPL-2.0-or-later
"""SQLite proof of concept against MMEX's real generated schema.

This reference writer is test-only. It is not invoked by the application.
All writes use an in-memory database, never a user's MMEX database.
"""
from datetime import date
from decimal import Decimal
from pathlib import Path
import sqlite3
import unittest

ROOT = Path(__file__).resolve().parents[3]
BASE_SCHEMA = ROOT / "src/table/tables_en.sql"
LOAN_SCHEMA = ROOT / "src/loan/LoanSchema.sql"


def one(db, sql, args=()):
    row = db.execute(sql, args).fetchone()
    if row is None:
        raise ValueError("Missing linked record")
    return row


def minor(value, scale):
    amount = Decimal(str(value)) * scale
    if amount != amount.to_integral_value():
        raise ValueError("Non-representable ledger amount")
    return int(amount)


def make_fixture():
    db = sqlite3.connect(":memory:")
    db.row_factory = sqlite3.Row
    db.execute("PRAGMA foreign_keys=ON")
    db.executescript(BASE_SCHEMA.read_text(encoding="utf-8"))
    db.execute("PRAGMA user_version=21")
    eur = one(db, "SELECT CURRENCYID FROM CURRENCYFORMATS_V1 WHERE CURRENCY_SYMBOL='EUR'")[0]
    for name, kind, initial in (("Pinco", "Checking", 2000),
                                ("Mutuo clearing", "Loan", 0), ("Other", "Checking", 100)):
        db.execute("""INSERT INTO ACCOUNTLIST_V1
            (ACCOUNTNAME,ACCOUNTTYPE,STATUS,INITIALBAL,INITIALDATE,FAVORITEACCT,CURRENCYID)
            VALUES (?,?,'Open',?,'2026-01-01','FALSE',?)""", (name, kind, initial, eur))
    for cname in ("Principal - test", "Interest - test", "Groceries - test"):
        db.execute("INSERT INTO CATEGORY_V1(CATEGNAME,ACTIVE,PARENTID) VALUES (?,1,-1)", (cname,))
    db.execute("INSERT INTO PAYEE_V1(PAYEENAME,ACTIVE) VALUES ('Lender - test',1)")
    db.commit()
    return db, eur


def account_id(db, name):
    return one(db, "SELECT ACCOUNTID FROM ACCOUNTLIST_V1 WHERE ACCOUNTNAME=?", (name,))[0]


def create_loan(db, currency, principal=50000):
    bank, clearing = account_id(db, "Pinco"), account_id(db, "Mutuo clearing")
    payee = one(db, "SELECT PAYEEID FROM PAYEE_V1 WHERE PAYEENAME='Lender - test'")[0]
    pcat = one(db, "SELECT CATEGID FROM CATEGORY_V1 WHERE CATEGNAME='Principal - test'")[0]
    icat = one(db, "SELECT CATEGID FROM CATEGORY_V1 WHERE CATEGNAME='Interest - test'")[0]
    with db:
        return db.execute("""INSERT INTO LOAN_V1
          (NAME,CLEARINGACCOUNTID,FUNDINGACCOUNTID,CURRENCYID,MINORSCALE,PAYEEID,
           PRINCIPALCATEGID,INTERESTCATEGID,BASEDATE,OPENINGPRINCIPALMINOR,
           ANNUALNOMINALPERCENT,REMAININGMONTHS,FIRSTDUEDATE)
          VALUES ('Mutuo',?,?,?,?,?,?,?,'2026-01-01',?,3,12,'2026-02-01')""",
            (clearing, bank, currency, 100, payee, pcat, icat, principal)).lastrowid


def expected_rows(loan, payment):
    bank, clearing = payment["FUNDINGACCOUNTID"], loan["CLEARINGACCOUNTID"]
    principal, interest = payment["PRINCIPALMINOR"], payment["INTERESTMINOR"]
    # role -> type, source, destination, amount in minor units, category
    rows = {}
    if principal:
        rows["FundingPrincipal"] = ("Transfer", bank, clearing, principal, None)
    if interest:
        rows["InterestExpense"] = ("Withdrawal", bank, None, interest, payment["INTERESTCATEGID"])
    if principal:
        rows["PrincipalExpense"] = ("Withdrawal", clearing, None, principal, payment["PRINCIPALCATEGID"])
    return rows


def assert_group(db, loan, payment):
    """Fail closed if a member is missing, edited independently or partly voided."""
    links = db.execute("""SELECT l.ROLE, t.* FROM LOANPAYMENTTRX_V1 l
       LEFT JOIN CHECKINGACCOUNT_V1 t ON t.TRANSID=l.TRANSID WHERE l.PAYMENTID=?""",
        (payment["PAYMENTID"],)).fetchall()
    expected = expected_rows(loan, payment)
    if {r["ROLE"] for r in links} != set(expected):
        raise ValueError("Incomplete payment group")
    for row in links:
        typ, source, dest, amount, cat = expected[row["ROLE"]]
        is_void = row["STATUS"] == "V"
        if row["TRANSID"] is None or row["DELETEDTIME"] or is_void != (payment["STATE"] == "Voided"):
            raise ValueError("Missing, deleted or partially voided transaction")
        if (row["TRANSCODE"] != typ or row["ACCOUNTID"] != source or
            (row["TOACCOUNTID"] if row["TOACCOUNTID"] and row["TOACCOUNTID"] > 0 else None) != dest or
            minor(row["TRANSAMOUNT"], loan["MINORSCALE"]) != amount or
            row["TRANSDATE"][:10] != payment["PAYMENTDATE"]):
            raise ValueError("Payment group does not match ledger")
        if typ == "Transfer" and minor(row["TOTRANSAMOUNT"], loan["MINORSCALE"]) != amount:
            raise ValueError("Transfer amount mismatch")
        if typ == "Withdrawal" and (row["CATEGID"] != cat or row["PAYEEID"] != payment["PAYEEID"]):
            raise ValueError("Expense category or payee mismatch")


def outstanding(db, loanid):
    loan = one(db, "SELECT * FROM LOAN_V1 WHERE LOANID=?", (loanid,))
    balance = loan["OPENINGPRINCIPALMINOR"]
    for p in db.execute("SELECT * FROM LOANPAYMENT_V1 WHERE LOANID=? ORDER BY PAYMENTDATE,PAYMENTID",
                        (loanid,)):
        assert_group(db, loan, p)
        if p["STATE"] == "Posted":
            balance -= p["PRINCIPALMINOR"]
            if balance < 0:
                raise ValueError("Overpaid loan")
    return balance


def insert_ledger(db, loan, payment, row):
    typ, source, dest, amount, category = row
    major = amount / loan["MINORSCALE"]
    return db.execute("""INSERT INTO CHECKINGACCOUNT_V1
       (ACCOUNTID,TOACCOUNTID,PAYEEID,TRANSCODE,TRANSAMOUNT,TOTRANSAMOUNT,STATUS,CATEGID,TRANSDATE)
       VALUES (?,?,?,?,?,?,'',?,?)""",
        (source, dest, -1 if typ == "Transfer" else payment["PAYEEID"],
         typ, major, major if typ == "Transfer" else None, category,
         payment["PAYMENTDATE"] + "T00:00:00")).lastrowid


def post(db, loanid, key, number, principal, interest, when="2026-02-01", fail=False):
    date.fromisoformat(when)
    # Acquire the write lock before reading outstanding principal and checking uniqueness.
    with db:
        db.execute("BEGIN IMMEDIATE")
        loan = one(db, "SELECT * FROM LOAN_V1 WHERE LOANID=?", (loanid,))
        if when < loan["BASEDATE"] or principal > outstanding(db, loanid):
            raise ValueError("Date or principal outside loan balance")
        for aid in (loan["FUNDINGACCOUNTID"], loan["CLEARINGACCOUNTID"]):
            account = one(db, "SELECT * FROM ACCOUNTLIST_V1 WHERE ACCOUNTID=?", (aid,))
            if account["CURRENCYID"] != loan["CURRENCYID"] or account["STATUS"] != "Open":
                raise ValueError("Unsupported payment account")
        pid = db.execute("""INSERT INTO LOANPAYMENT_V1
            (LOANID,PAYMENTKEY,KIND,INSTALLMENTNO,PAYMENTDATE,FUNDINGACCOUNTID,PAYEEID,
             PRINCIPALCATEGID,INTERESTCATEGID,PRINCIPALMINOR,INTERESTMINOR)
            VALUES (?,?,?,?,?,?,?,?,?,?,?)""",
            (loanid,key,"Scheduled" if number is not None else "Extra",number,when,
             loan["FUNDINGACCOUNTID"],loan["PAYEEID"],loan["PRINCIPALCATEGID"],
             loan["INTERESTCATEGID"],principal,interest)).lastrowid
        payment = one(db, "SELECT * FROM LOANPAYMENT_V1 WHERE PAYMENTID=?", (pid,))
        for role, row in expected_rows(loan, payment).items():
            tid = insert_ledger(db, loan, payment, row)
            if fail:
                raise RuntimeError("Injected failure after first ledger write")
            db.execute("INSERT INTO LOANPAYMENTTRX_V1(PAYMENTID,TRANSID,ROLE) VALUES (?,?,?)",
                       (pid,tid,role))
        assert_group(db,loan,payment)
        outstanding(db,loanid)
        return pid


def void_or_restore(db, pid, restore=False):
    """Prototype only for unreconciled payments; production needs policy for reconciled ones."""
    with db:
        db.execute("BEGIN IMMEDIATE")
        p = one(db, "SELECT * FROM LOANPAYMENT_V1 WHERE PAYMENTID=?", (pid,))
        loan = one(db, "SELECT * FROM LOAN_V1 WHERE LOANID=?", (p["LOANID"],))
        assert_group(db,loan,p)
        if db.execute("""SELECT 1 FROM CHECKINGACCOUNT_V1 WHERE STATUS='R'
            AND TRANSID IN (SELECT TRANSID FROM LOANPAYMENTTRX_V1 WHERE PAYMENTID=?)""",(pid,)).fetchone():
            raise ValueError("Reconciled group")
        db.execute("""UPDATE CHECKINGACCOUNT_V1 SET STATUS=? WHERE TRANSID IN
            (SELECT TRANSID FROM LOANPAYMENTTRX_V1 WHERE PAYMENTID=?)""",("" if restore else "V",pid))
        db.execute("UPDATE LOANPAYMENT_V1 SET STATE=? WHERE PAYMENTID=?",
                   ("Posted" if restore else "Voided",pid))
        outstanding(db,p["LOANID"])



def edit_payment_amounts(db, pid, principal, interest):
    """Unreconciled same-role edit; keep ledger transaction IDs unchanged."""
    with db:
        db.execute("BEGIN IMMEDIATE")
        old = one(db, "SELECT * FROM LOANPAYMENT_V1 WHERE PAYMENTID=?", (pid,))
        loan = one(db, "SELECT * FROM LOAN_V1 WHERE LOANID=?", (old["LOANID"],))
        assert_group(db, loan, old)
        if old["STATE"] != "Posted" or db.execute("""SELECT 1 FROM CHECKINGACCOUNT_V1
            WHERE STATUS='R' AND TRANSID IN
            (SELECT TRANSID FROM LOANPAYMENTTRX_V1 WHERE PAYMENTID=?)""", (pid,)).fetchone():
            raise ValueError("Payment is not editable")
        db.execute("UPDATE LOANPAYMENT_V1 SET PRINCIPALMINOR=?,INTERESTMINOR=? WHERE PAYMENTID=?",
                   (principal, interest, pid))
        new = one(db, "SELECT * FROM LOANPAYMENT_V1 WHERE PAYMENTID=?", (pid,))
        rows = expected_rows(loan, new)
        if set(rows) != set(expected_rows(loan, old)):
            raise ValueError("Prototype cannot change payment posting roles")
        for role, row in rows.items():
            tid = one(db, "SELECT TRANSID FROM LOANPAYMENTTRX_V1 WHERE PAYMENTID=? AND ROLE=?",
                      (pid, role))[0]
            major = row[3] / loan["MINORSCALE"]
            db.execute("UPDATE CHECKINGACCOUNT_V1 SET TRANSAMOUNT=?,TOTRANSAMOUNT=? WHERE TRANSID=?",
                       (major, major if row[0] == "Transfer" else None, tid))
        assert_group(db, loan, new)
        outstanding(db, old["LOANID"])


def ledger_balance(db, aid):
    initial = one(db,"SELECT INITIALBAL FROM ACCOUNTLIST_V1 WHERE ACCOUNTID=?",(aid,))[0]
    rows = db.execute("""SELECT * FROM CHECKINGACCOUNT_V1
        WHERE COALESCE(STATUS,'') <> 'V' AND COALESCE(DELETEDTIME,'')=''""")
    balance = minor(initial,100)
    for t in rows:
        amount = minor(t["TRANSAMOUNT"],100)
        if t["ACCOUNTID"] == aid:
            balance += amount if t["TRANSCODE"] == "Deposit" else -amount
        if t["TRANSCODE"] == "Transfer" and t["TOACCOUNTID"] == aid:
            balance += minor(t["TOTRANSAMOUNT"],100)
    return balance


def report_expenses(db, aid=None):
    results = db.execute("""SELECT TRANSAMOUNT FROM CHECKINGACCOUNT_V1
        WHERE TRANSCODE='Withdrawal' AND COALESCE(STATUS,'')<>'V'
        AND COALESCE(DELETEDTIME,'')='' AND (? IS NULL OR ACCOUNTID=?)""", (aid,aid))
    return sum(minor(row[0],100) for row in results)


class LoanSchemaTest(unittest.TestCase):
    def setUp(self):
        self.db,self.eur = make_fixture()
        self.addCleanup(self.db.close)
        self.bank = account_id(self.db,"Pinco")
        self.clearing = account_id(self.db,"Mutuo clearing")
        self.db.executescript(LOAN_SCHEMA.read_text(encoding="utf-8"))
        self.loan = create_loan(self.db,self.eur)

    def test_payment_and_reports(self):
        post(self.db,self.loan,"scheduled:1",1,50000,5000)
        self.assertEqual(ledger_balance(self.db,self.bank),145000)
        self.assertEqual(ledger_balance(self.db,self.clearing),0)
        self.assertEqual(outstanding(self.db,self.loan),0)
        self.assertEqual(report_expenses(self.db),55000)
        self.assertEqual(report_expenses(self.db,self.bank),5000)
        self.assertEqual(self.db.execute("SELECT COUNT(*) FROM LOANPAYMENTTRX_V1").fetchone()[0],3)

    def test_duplicate_occurrence(self):
        post(self.db,self.loan,"scheduled:1",1,10000,1000)
        with self.assertRaises(sqlite3.IntegrityError):
            post(self.db,self.loan,"another-key",1,10000,1000)
        with self.assertRaises(sqlite3.IntegrityError):
            post(self.db,self.loan,"scheduled:1",2,10000,1000)
        self.assertEqual(outstanding(self.db,self.loan),40000)
        self.assertEqual(self.db.execute("SELECT COUNT(*) FROM CHECKINGACCOUNT_V1").fetchone()[0],3)

    def test_atomic_rollback(self):
        with self.assertRaises(RuntimeError):
            post(self.db,self.loan,"scheduled:1",1,50000,5000,fail=True)
        for table in ("LOANPAYMENT_V1","LOANPAYMENTTRX_V1","CHECKINGACCOUNT_V1"):
            self.assertEqual(self.db.execute("SELECT COUNT(*) FROM "+table).fetchone()[0],0)
        self.assertEqual(outstanding(self.db,self.loan),50000)

    def test_incomplete_or_independently_edited_group(self):
        pid=post(self.db,self.loan,"scheduled:1",1,10000,1000)
        tid=one(self.db,"SELECT TRANSID FROM LOANPAYMENTTRX_V1 WHERE PAYMENTID=? AND ROLE='PrincipalExpense'",(pid,))[0]
        with self.db:
            self.db.execute("UPDATE CHECKINGACCOUNT_V1 SET TRANSAMOUNT=99 WHERE TRANSID=?",(tid,))
        with self.assertRaisesRegex(ValueError,"does not match"):
            outstanding(self.db,self.loan)
        # Foreign keys prevent accidentally deleting a linked ledger entry in this fixture.
        with self.assertRaises(sqlite3.IntegrityError),self.db:
            self.db.execute("DELETE FROM CHECKINGACCOUNT_V1 WHERE TRANSID=?",(tid,))

    def test_void_restore_and_overpayment(self):
        pid=post(self.db,self.loan,"scheduled:1",1,50000,5000)
        void_or_restore(self.db,pid)
        self.assertEqual(outstanding(self.db,self.loan),50000)
        self.assertEqual(report_expenses(self.db),0)
        self.assertEqual(ledger_balance(self.db,self.bank),200000)
        void_or_restore(self.db,pid,restore=True)
        self.assertEqual(outstanding(self.db,self.loan),0)
        self.assertEqual(report_expenses(self.db),55000)
        with self.assertRaises(ValueError):
            post(self.db,self.loan,"scheduled:2",2,1,1)

    def test_group_edit_and_rollback(self):
        pid=post(self.db,self.loan,"scheduled:1",1,10000,1000)
        ids=[r[0] for r in self.db.execute("SELECT TRANSID FROM LOANPAYMENTTRX_V1 ORDER BY TRANSID")]
        edit_payment_amounts(self.db,pid,20000,2000)
        self.assertEqual(outstanding(self.db,self.loan),30000)
        self.assertEqual(report_expenses(self.db),22000)
        self.assertEqual(ledger_balance(self.db,self.clearing),0)
        self.assertEqual(ids,[r[0] for r in self.db.execute("SELECT TRANSID FROM LOANPAYMENTTRX_V1 ORDER BY TRANSID")])
        with self.assertRaises(ValueError):
            edit_payment_amounts(self.db,pid,60000,2000)
        self.assertEqual(outstanding(self.db,self.loan),30000)
        self.assertEqual(report_expenses(self.db),22000)

    def test_partial_void_detected(self):
        pid=post(self.db,self.loan,"scheduled:1",1,10000,1000)
        with self.db:
            self.db.execute("""UPDATE CHECKINGACCOUNT_V1 SET STATUS='V' WHERE TRANSID=(
                SELECT TRANSID FROM LOANPAYMENTTRX_V1 WHERE PAYMENTID=? AND ROLE='InterestExpense')""",(pid,))
        with self.assertRaisesRegex(ValueError,"partially voided"):
            outstanding(self.db,self.loan)

    def test_interest_only_and_partial_early_payment(self):
        post(self.db,self.loan,"scheduled:1",1,0,5000)
        self.assertEqual(outstanding(self.db,self.loan),50000)
        post(self.db,self.loan,"extra:1",None,20000,0,"2026-02-02")
        self.assertEqual(outstanding(self.db,self.loan),30000)
        self.assertEqual(ledger_balance(self.db,self.clearing),0)
        self.assertEqual(report_expenses(self.db),25000)

    def test_ordinary_existing_data_unchanged(self):
        db,eur=make_fixture()
        self.addCleanup(db.close)
        db.execute("""INSERT INTO CHECKINGACCOUNT_V1(ACCOUNTID,PAYEEID,TRANSCODE,TRANSAMOUNT,STATUS,TRANSDATE)
            VALUES (1,-1,'Withdrawal',10,'R','2026-01-15T00:00:00')""")
        db.commit()
        old=[tuple(r) for r in db.execute("SELECT * FROM CHECKINGACCOUNT_V1")]
        tables={r[0] for r in db.execute("SELECT name FROM sqlite_master WHERE type='table'")}
        db.executescript(LOAN_SCHEMA.read_text(encoding="utf-8"))
        self.assertEqual(old,[tuple(r) for r in db.execute("SELECT * FROM CHECKINGACCOUNT_V1")])
        self.assertEqual(db.execute("PRAGMA user_version").fetchone()[0],21)
        new={r[0] for r in db.execute("SELECT name FROM sqlite_master WHERE type='table'")}
        self.assertEqual(new-tables,{"LOAN_V1","LOANPAYMENT_V1","LOANPAYMENTTRX_V1"})
        create_loan(db,eur)
        self.assertEqual(report_expenses(db),1000)

    def test_same_account_and_negative_amount_rejected(self):
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.db.execute("UPDATE LOAN_V1 SET FUNDINGACCOUNTID=CLEARINGACCOUNTID WHERE LOANID=?",(self.loan,))
        with self.assertRaises(sqlite3.IntegrityError):
            post(self.db,self.loan,"scheduled:1",1,-1,1000)


if __name__ == "__main__":
    unittest.main(verbosity=2)
