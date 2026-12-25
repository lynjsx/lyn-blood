/* SQLite: statements that stay prepared, and a connection that the next request finds as the first one did */
#define _POSIX_C_SOURCE 200809L
#include "lyn_ready.h"
#include "lyn_ascii.h"
#include "lyn_remote.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { KEPT = 64, LONGEST = 10000 }; /* a longer one was put together for once */

/* What a PRAGMA sets for the connection and not in the file */
static const char *const SETS[] = {"foreign_keys", "defer_foreign_keys", "ignore_check_constraints", "query_only", "recursive_triggers", "read_uncommitted", "reverse_unordered_selects",
                                   "writable_schema", "legacy_alter_table", "synchronous", "busy_timeout", "cache_size", "temp_store", "automatic_index", "trusted_schema", "cell_size_check", "locking_mode"};
enum { SETTINGS = sizeof(SETS) / sizeof(*SETS) };

typedef struct { char *sql; size_t len; sqlite3_stmt *stmt; uint64_t used; bool out; LynVal *with; } One;
struct LynReady {
    One      all[KEPT];
    size_t   n;
    uint64_t turn;
    bool     stays;         /* something of this request may be left */
    char     was[SETTINGS][24];
    LynVal  *own;           /* what @Init made in temp and attached: it stays */
};

static struct LynReady *of(LynDb *db) {
    if (!db->ready) db->ready = (struct LynReady *)calloc(1, sizeof(struct LynReady));
    return db->ready;
}

/* ---------------- Statements ---------------- */

/* PRAGMA, CREATE and the like are rare, and some of them don't run while others wait */
static bool often(const char *sql) {
    static const char *const WORDS[] = {"SELECT", "INSERT", "UPDATE", "DELETE", "WITH", "REPLACE", "VALUES", NULL};
    while (isspace((unsigned char)*sql)) sql++;
    for (int i = 0; WORDS[i]; i++) {
        size_t n = strlen(WORDS[i]);
        if (lyn_strncasecmp(sql, WORDS[i], n) == 0 && !isalnum((unsigned char)sql[n]) && sql[n] != '_') return true;
    }
    return false;
}

static void let_go(struct LynReady *r, size_t i) {
    sqlite3_finalize(r->all[i].stmt);
    free(r->all[i].sql);
    lyn_free(r->all[i].with);
    r->all[i] = r->all[--r->n];
}

int lyn_ready_take(LynDb *db, const char *sql, sqlite3_stmt **stmt, const char **rest) {
    struct LynReady *r = of(db);
    size_t len = strlen(sql);
    *stmt = NULL;
    for (size_t i = 0; i < r->n; i++) {
        One *o = &r->all[i];
        if (o->len != len || o->out || memcmp(o->sql, sql, len) != 0) continue;
        o->used = ++r->turn;
        o->out = true;
        *stmt = o->stmt;
        *rest = "";
        return SQLITE_OK;
    }
    bool keep = len <= LONGEST && often(sql);
    int rc = sqlite3_prepare_v3((sqlite3 *)db->sqlite_handle, sql, -1, keep ? SQLITE_PREPARE_PERSISTENT : 0, stmt, rest);
    if (rc != SQLITE_OK || !*stmt || !keep) return rc;
    const char *more = *rest;
    while (*more == ';' || isspace((unsigned char)*more)) more++;
    if (*more) return rc;
    if (r->n == KEPT) { /* the one that waits longest goes */
        size_t old = KEPT;
        for (size_t i = 0; i < r->n; i++) if (!r->all[i].out && (old == KEPT || r->all[i].used < r->all[old].used)) old = i;
        if (old == KEPT) return rc;
        let_go(r, old);
    }
    r->all[r->n++] = (One){lyn_strndup(sql, len), len, *stmt, ++r->turn, true, NULL};
    return rc;
}

void lyn_ready_give(LynDb *db, sqlite3_stmt *stmt, bool failed) {
    struct LynReady *r = of(db);
    for (size_t i = 0; i < r->n; i++) {
        if (r->all[i].stmt != stmt) continue;
        r->all[i].out = false;
        if (failed) { let_go(r, i); return; }
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt); /* nothing of a visitor's stays in it */
        return;
    }
    sqlite3_finalize(stmt);
}

LynVal **lyn_ready_with(LynDb *db, const sqlite3_stmt *stmt) {
    struct LynReady *r = of(db);
    for (size_t i = 0; stmt && i < r->n; i++) if (r->all[i].stmt == stmt) return &r->all[i].with;
    return NULL;
}

void lyn_ready_drop(LynDb *db) { while (db->ready && db->ready->n) let_go(db->ready, db->ready->n - 1); }

void lyn_ready_free(LynDb *db) {
    if (!db->ready) return;
    lyn_ready_drop(db);
    lyn_free(db->ready->own);
    free(db->ready);
    db->ready = NULL;
}

/* ---------------- The connection ---------------- */

static LynVal *names(LynDb *db, const char *sql) {
    LynVal *all = lyn_arr();
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2((sqlite3 *)db->sqlite_handle, sql, -1, &st, NULL) == SQLITE_OK)
        while (sqlite3_step(st) == SQLITE_ROW) {
            LynVal *one = lyn_arr();
            for (int c = 0; c < 2; c++) { const char *s = (const char *)sqlite3_column_text(st, c); lyn_arr_push(one, lyn_str(s ? s : "")); }
            lyn_arr_push(all, one);
        }
    sqlite3_finalize(st);
    return all;
}

/* Tables, views and triggers in temp, and attached files, each as [kind, name] */
static LynVal *things(LynDb *db) {
    return names(db, "SELECT type, name FROM sqlite_temp_master WHERE type IN ('trigger', 'view', 'table') AND name NOT LIKE 'sqlite~_%' ESCAPE '~' "
                     "UNION ALL SELECT 'file', name FROM pragma_database_list WHERE name NOT IN ('main', 'temp')");
}

static void setting(LynDb *db, int i, char out[24]) {
    char sql[64];
    sqlite3_stmt *st = NULL;
    out[0] = '\0';
    snprintf(sql, sizeof(sql), "PRAGMA %s", SETS[i]);
    if (sqlite3_prepare_v2((sqlite3 *)db->sqlite_handle, sql, -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
        snprintf(out, 24, "%s", sqlite3_column_text(st, 0) ? (const char *)sqlite3_column_text(st, 0) : "");
    sqlite3_finalize(st);
}

void lyn_ready_look(LynDb *db) {
    struct LynReady *r = of(db);
    for (int i = 0; i < SETTINGS; i++) setting(db, i, r->was[i]);
    lyn_free(r->own);
    r->own = things(db);
    r->stays = false;
}

void lyn_ready_note(LynDb *db, const char *sql) {
    struct LynReady *r = of(db);
    r->stays = r->stays || lyn_sql_stays(LYN_SQLITE, sql);
}

bool lyn_ready_stays(const LynDb *db) { return db->ready && db->ready->stays; }

static bool is_in(const LynVal *list, const LynVal *one) {
    for (size_t i = 0; i < lyn_arr_len(list); i++) {
        const LynVal *o = lyn_arr_get(list, i);
        if (strcmp(lyn_arr_get(o, 0)->u.s.ptr, lyn_arr_get(one, 0)->u.s.ptr) == 0 && strcmp(lyn_arr_get(o, 1)->u.s.ptr, lyn_arr_get(one, 1)->u.s.ptr) == 0) return true;
    }
    return false;
}

bool lyn_ready_clean(LynDb *db) {
    struct LynReady *r = of(db);
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    sqlite3_set_last_insert_rowid(h, 0); /* the id of a visitor's row is no other's */
    if (!r->stays) return false;
    r->stays = false;
    /* first the settings: some of them forbid the rest */
    for (int i = 0; i < SETTINGS; i++) {
        char now[24], sql[96];
        setting(db, i, now);
        if (!r->was[i][0] || strcmp(now, r->was[i]) == 0) continue;
        snprintf(sql, sizeof(sql), "PRAGMA %s = %s", SETS[i], r->was[i]);
        sqlite3_exec(h, sql, NULL, NULL, NULL);
    }
    LynVal *now = things(db);
    for (size_t i = 0; i < lyn_arr_len(now); i++) {
        const LynVal *one = lyn_arr_get(now, i);
        if (is_in(r->own, one)) continue;
        const char *kind = lyn_arr_get(one, 0)->u.s.ptr, *name = lyn_arr_get(one, 1)->u.s.ptr;
        char *sql = strcmp(kind, "file") == 0 ? sqlite3_mprintf("DETACH \"%w\"", name) : sqlite3_mprintf("DROP %s IF EXISTS temp.\"%w\"", kind, name), *why = NULL;
        if (sqlite3_exec(h, sql, NULL, NULL, &why) != SQLITE_OK) fprintf(stderr, "[lyn] %s: %s\n", sql, why ? why : "");
        sqlite3_free(why);
        sqlite3_free(sql);
    }
    lyn_free(now);
    return true;
}
