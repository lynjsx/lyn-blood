/* Transactions with savepoints inside, and after-commit callbacks */
#define _POSIX_C_SOURCE 200809L
#include "lyn_tx.h"
#include "lyn_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { LynAfterFn fn, drop; void *arg; int level; } After;
struct LynTx { int level; bool outside; After *a; size_t n, cap; }; /* outside: the outermost was begun with plain SQL */

static struct LynTx *tx_of(LynDb *db) {
    if (!db->tx) db->tx = (struct LynTx *)calloc(1, sizeof(struct LynTx));
    return db->tx;
}

/* What was registered in this level or further in never runs */
static void drop_from(struct LynTx *t, int level) {
    size_t keep = 0;
    for (size_t i = 0; i < t->n; i++) {
        After a = t->a[i];
        if (a.level < level) { t->a[keep++] = a; continue; }
        if (a.drop) a.drop(a.arg);
    }
    t->n = keep;
}

/* A database ends a transaction by itself after some errors, and an app may write COMMIT itself: then nothing is open any more */
static void look(LynDb *db) {
    struct LynTx *t = tx_of(db);
    if (!t->level || lyn_db_in_transaction(db)) return;
    t->level = 0;
    t->outside = false;
    drop_from(t, 0);
}

int lyn_db_level(LynDb *db) {
    if (!db) return 0;
    look(db);
    return db->tx->level;
}

bool lyn_db_begin(LynDb *db) {
    if (!db) return false;
    look(db);
    struct LynTx *t = db->tx;
    char sql[48];
    if (!t->level && lyn_db_in_transaction(db)) { t->level = 1; t->outside = true; } /* begun with db_exec("BEGIN"): this one goes inside */
    if (t->level) snprintf(sql, sizeof(sql), "SAVEPOINT lyn_%d", t->level + 1);
    if (lyn_db_exec(db, t->level ? sql : lyn_db_begin_sql(db), NULL) < 0) { if (t->outside && t->level == 1) { t->level = 0; t->outside = false; } return false; }
    t->level++;
    return true;
}

static void leave(struct LynTx *t) {
    t->level--;
    if (t->outside && t->level == 1) { t->level = 0; t->outside = false; } /* the rest is the app's own */
}

/* When it fails (a deferred foreign key, a full disk) nothing of it stays, and what comes next isn't part of it */
bool lyn_db_commit(LynDb *db) {
    if (!db) return false;
    look(db);
    struct LynTx *t = db->tx;
    bool inner = t->level > 1;
    if (inner) {
        char sql[48];
        snprintf(sql, sizeof(sql), "RELEASE SAVEPOINT lyn_%d", t->level);
        if (lyn_db_exec(db, sql, NULL) < 0) { lyn_db_rollback(db); return false; } /* PostgreSQL, after an error: this one is undone, the outer one goes on */
        for (size_t i = 0; i < t->n; i++) if (t->a[i].level >= t->level) t->a[i].level = t->level - 1;
        bool outside = t->outside && t->level == 2;
        leave(t);
        if (!outside) return true;
        /* inside of a transaction of the app's own SQL nobody hears of its COMMIT: they run now */
    }
    After *a = t->a;
    size_t n = t->n;
    t->a = NULL; t->n = t->cap = 0; /* one of them may begin a transaction, and register more. So may what hears of the tables at the COMMIT */
    if (!inner) {
        if (lyn_db_exec(db, "COMMIT", NULL) < 0) {
            for (size_t i = 0; i < n; i++) if (a[i].drop) a[i].drop(a[i].arg);
            free(a);
            lyn_db_end_request(db);
            return false;
        }
        t->level = 0;
    }
    for (size_t i = 0; i < n; i++) { a[i].fn(a[i].arg); if (a[i].drop) a[i].drop(a[i].arg); }
    free(a);
    return true;
}

bool lyn_db_rollback(LynDb *db) {
    if (!db) return false;
    look(db);
    struct LynTx *t = db->tx;
    if (t->level > 1) {
        char sql[96];
        snprintf(sql, sizeof(sql), "ROLLBACK TO SAVEPOINT lyn_%d", t->level);
        bool ok = lyn_db_exec(db, sql, NULL) >= 0;
        snprintf(sql, sizeof(sql), "RELEASE SAVEPOINT lyn_%d", t->level);
        ok = ok && lyn_db_exec(db, sql, NULL) >= 0;
        drop_from(t, t->level);
        leave(t);
        return ok;
    }
    drop_from(t, 0);
    t->level = 0;
    return lyn_db_exec(db, "ROLLBACK", NULL) >= 0;
}

void lyn_db_after(LynDb *db, LynAfterFn fn, void *arg, LynAfterFn drop) {
    if (!fn) return;
    if (!db || !lyn_db_level(db)) { fn(arg); if (drop) drop(arg); return; }
    struct LynTx *t = db->tx;
    if (t->n >= t->cap) { t->cap = t->cap ? t->cap * 2 : 8; t->a = (After *)realloc(t->a, t->cap * sizeof(After)); }
    t->a[t->n++] = (After){fn, drop, arg, t->level};
}

void lyn_tx_forget(LynDb *db) {
    if (!db || !db->tx) return;
    drop_from(db->tx, 0);
    db->tx->level = 0;
    db->tx->outside = false;
}

void lyn_tx_free(LynDb *db) {
    if (!db || !db->tx) return;
    lyn_tx_forget(db);
    free(db->tx->a);
    free(db->tx);
    db->tx = NULL;
}

/* ---------------- For apps ---------------- */

static LynDb *cur_db(void) { LynReqCtx *rc = lyn_cur_rc(); return rc && rc->app ? rc->app->db : NULL; }

bool db_transaction(bool (*work)(void *arg), void *arg) {
    LynReqCtx *rc = lyn_cur_rc();
    LynDb *db = cur_db();
    if (!db || !work) return false;
    int was = rc->err_status, level = lyn_db_level(db);
    if (!lyn_db_begin(db)) return false;
    bool ok = work(arg) && rc->err_status == was;
    while (lyn_db_level(db) > level + 1) lyn_db_rollback(db); /* one that work left open */
    if (lyn_db_level(db) <= level) return false; /* the database has ended it */
    if (ok) return lyn_db_commit(db);
    lyn_db_rollback(db);
    return false;
}

typedef struct { void (*fn)(const LynVal *data); LynVal *data; } Told;
static void tell(void *arg) { Told *t = (Told *)arg; t->fn(t->data); }
static void told(void *arg) { Told *t = (Told *)arg; lyn_free(t->data); free(t); }

void db_after_commit(void (*fn)(const LynVal *data), const LynVal *data) {
    if (!fn) return;
    Told *t = (Told *)calloc(1, sizeof(Told));
    t->fn = fn;
    t->data = lyn_clone(data);
    lyn_db_after(cur_db(), tell, t, told);
}

int db_level(void) { LynDb *db = cur_db(); return db ? lyn_db_level(db) : 0; }
