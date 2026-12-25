/* Answers of the database that are kept (lyn_cached.h). Which tables one has read isn't asked: every name in its SQL counts as
 * one, and so does every name in a statement that writes. Where that isn't enough, for views, triggers and foreign keys that
 * change other tables, an answer is over as soon as anything is written. */
#define _POSIX_C_SOURCE 200809L
#include "lyn_cached.h"
#include "lyn_ascii.h"
#include "lyn_remote.h"

#include <sqlite3.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { MOST = 1000, MOST_NAMES = 5000, MOST_BYTES = 32 * 1024 * 1024, MOST_ONE = 4 * 1024 * 1024 };

typedef struct {
    char    *key;       /* the SQL, and the values with their types */
    size_t   len, size;
    uint64_t hash;
    LynVal  *rows, *names;
    bool     wide;      /* any write may have changed it */
    uint64_t asked;     /* the tick when it was asked: what was written later isn't in it */
    int64_t  until;
    uint64_t used;
} Kept;

struct LynCached {
    Kept     all[MOST];
    size_t   n, size;
    uint64_t tick, turn;
    uint64_t any, everything;   /* the tick of the last write, and of the last that may have changed all */
    LynVal  *written;           /* {name: the tick of the last write} */
    LynVal  *open;              /* names that the open transaction has written */
    bool     open_everything;
};

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool in_transaction(const LynDb *db) {
    return db->remote ? lyn_remote_in_transaction(db->remote) : db->sqlite_handle && !sqlite3_get_autocommit((sqlite3 *)db->sqlite_handle);
}

/* ---------------- What was written ---------------- */

/* Lyn writes its sessions with almost every request, and no app has a view or a trigger on them */
static bool is_lyns(const char *name) { return strncmp(name, "lyn_", 4) == 0 || strncmp(name, "_lyn_", 5) == 0; }

static void write_all_of(struct LynCached *c) {
    c->everything = ++c->tick;
    lyn_free(c->written);
    c->written = lyn_obj();
}

static void write_names(struct LynCached *c, const LynVal *names, bool lyns) {
    if (names->u.o.len + c->written->u.o.len > MOST_NAMES) { write_all_of(c); return; }
    c->tick++;
    if (!lyns) c->any = c->tick;
    for (size_t i = 0; i < names->u.o.len; i++) lyn_obj_set_int(c->written, names->u.o.entries[i].key, (int64_t)c->tick);
}

/* more: another transaction is open now (COMMIT AND CHAIN, or MySQL's START TRANSACTION inside of one), so all of it counts again at its end */
static void committed(struct LynCached *c, bool more) {
    if (c->open_everything) write_all_of(c);
    else if (c->open->u.o.len) write_names(c, c->open, false);
    if (more) return;
    if (c->open->u.o.len) { lyn_free(c->open); c->open = lyn_obj(); }
    c->open_everything = false;
}

void lyn_cached_undo(LynDb *db) {
    struct LynCached *c = db->cached;
    if (!c) return;
    lyn_free(c->open);
    c->open = lyn_obj();
    c->open_everything = false;
}

void lyn_cached_note(LynDb *db, const char *sql) {
    struct LynCached *c = db->cached;
    if (!c) return; /* nothing was ever kept */
    const LynDbKind kind = lyn_db_kind(db);
    const char *target = "";
    LynVal *names = NULL;
    int writes = sql ? lyn_sql_writes(kind, sql) : 2;
    if (writes == 1 && !(names = lyn_sql_names(kind, sql, &target))) writes = 2;
    if (in_transaction(db)) { /* others hear of it at the COMMIT, and never after a ROLLBACK */
        for (size_t i = 0; writes == 1 && i < names->u.o.len; i++) lyn_obj_set_bool(c->open, names->u.o.entries[i].key, true);
        if (writes == 2 || c->open->u.o.len > MOST_NAMES) c->open_everything = true;
        if (!sql || (writes == 0 && lyn_sql_is_commit(kind, sql))) committed(c, true);
    } else {
        if (sql && lyn_sql_is_rollback(kind, sql)) lyn_cached_undo(db); else committed(c, false);
        if (writes == 2) write_all_of(c);
        else if (writes == 1) write_names(c, names, is_lyns(target));
    }
    lyn_free(names);
}

/* ---------------- What is kept ---------------- */

static void let_go(struct LynCached *c, size_t i) {
    Kept *k = &c->all[i];
    c->size -= k->size;
    free(k->key);
    lyn_free(k->rows);
    lyn_free(k->names);
    *k = c->all[--c->n];
}

void lyn_cached_free(LynDb *db) {
    struct LynCached *c = db->cached;
    if (!c) return;
    while (c->n) let_go(c, c->n - 1);
    lyn_free(c->written);
    lyn_free(c->open);
    free(c);
    db->cached = NULL;
}

static bool counts(const struct LynCached *c, const Kept *k, int64_t now) {
    if (now >= k->until || c->everything > k->asked || (k->wide && c->any > k->asked)) return false;
    for (size_t i = 0; i < k->names->u.o.len; i++)
        if ((uint64_t)lyn_obj_get_int(c->written, k->names->u.o.entries[i].key, 0) > k->asked) return false;
    return true;
}

/* 1, 1.0, "1" and true are four values, and NULL is a fifth */
static void put_value(LynBuf *b, const LynVal *v) {
    size_t n = 0;
    char *s = !v || v->type == LYN_NULL ? NULL : lyn_remote_text(v, &n);
    lynbuf_appendf(b, "%d:%zu:", v ? (int)v->type : (int)LYN_NULL, n);
    lynbuf_append(b, s ? s : "", n);
    free(s);
}

static void put_key(LynBuf *b, const char *sql, const LynVal *params) {
    lynbuf_append(b, sql, strlen(sql) + 1);
    if (params && params->type == LYN_ARR) for (size_t i = 0; i < params->u.a.len; i++) put_value(b, params->u.a.items[i]);
    else if (params && params->type == LYN_OBJ) for (size_t i = 0; i < params->u.o.len; i++) {
        const char *k = params->u.o.entries[i].key;
        lynbuf_append(b, k, strlen(k) + 1);
        put_value(b, params->u.o.entries[i].val);
    }
}

static uint64_t hash_of(const char *s, size_t n) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 1099511628211ULL;
    return h;
}

/* About what it takes in memory */
static size_t size_of(const LynVal *v) {
    size_t n = sizeof(LynVal);
    if (!v) return 0;
    if (v->type == LYN_STR) n += v->u.s.len + 1;
    else if (v->type == LYN_ARR) for (size_t i = 0; i < v->u.a.len; i++) n += sizeof(LynVal *) + size_of(v->u.a.items[i]);
    else if (v->type == LYN_OBJ) for (size_t i = 0; i < v->u.o.len; i++) n += 4 * sizeof(void *) + strlen(v->u.o.entries[i].key) + 1 + size_of(v->u.o.entries[i].val);
    return n;
}

/* Can a statement here change a table that it doesn't name, or this one read one that it doesn't name? */
static bool is_wide(LynDb *db, const LynVal *names) {
    static const char *const ASK[] = {
        [LYN_SQLITE] = "SELECT CASE type WHEN 'view' THEN name ELSE '' END AS name FROM sqlite_master WHERE type IN ('view', 'trigger') "
                       "UNION ALL SELECT '' FROM sqlite_master m JOIN pragma_foreign_key_list(m.name) f WHERE m.type = 'table' AND (f.on_delete NOT IN ('NO ACTION', 'RESTRICT') OR f.on_update NOT IN ('NO ACTION', 'RESTRICT')) "
                       "UNION ALL SELECT CASE type WHEN 'view' THEN name ELSE '' END FROM sqlite_temp_master WHERE type IN ('view', 'trigger')",
        [LYN_PGSQL] = "SELECT c.relname AS name FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace WHERE c.relkind IN ('v', 'm') AND n.nspname NOT IN ('pg_catalog', 'information_schema') "
                      "UNION ALL SELECT '' WHERE EXISTS (SELECT 1 FROM pg_trigger WHERE NOT tgisinternal) OR EXISTS (SELECT 1 FROM pg_inherits) "
                      "OR EXISTS (SELECT 1 FROM pg_constraint WHERE contype = 'f' AND (confdeltype IN ('c', 'n', 'd') OR confupdtype IN ('c', 'n', 'd')))",
        [LYN_MYSQL] = "SELECT TABLE_NAME AS name FROM information_schema.VIEWS WHERE TABLE_SCHEMA NOT IN ('sys', 'mysql', 'information_schema', 'performance_schema') "
                      "UNION ALL SELECT '' FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = DATABASE() "
                      "UNION ALL SELECT '' FROM information_schema.REFERENTIAL_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = DATABASE() AND (DELETE_RULE IN ('CASCADE', 'SET NULL') OR UPDATE_RULE IN ('CASCADE', 'SET NULL'))"};
    bool wide = false;
    if (db->remote) {
        LynDone d;
        if (!lyn_remote_run(db->remote, ASK[db->remote->kind], NULL, true, &d)) wide = true;
        for (size_t i = 0; !wide && i < lyn_arr_len(d.rows); i++) {
            const char *name = lyn_obj_get_str(lyn_arr_get(d.rows, i), "name", "");
            char *low = lyn_sql_low(name);
            wide = !*name || lyn_obj_has(names, low);
            free(low);
        }
        lyn_free(d.rows);
        return wide;
    }
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2((sqlite3 *)db->sqlite_handle, ASK[LYN_SQLITE], -1, &st, NULL) != SQLITE_OK) wide = true;
    while (!wide && sqlite3_step(st) == SQLITE_ROW) {
        const char *name = (const char *)sqlite3_column_text(st, 0);
        char *low = lyn_sql_low(name ? name : "");
        wide = !*low || lyn_obj_has(names, low);
        free(low);
    }
    sqlite3_finalize(st);
    return wide;
}

static void keep(struct LynCached *c, Kept k) {
    for (size_t i = c->n; i-- > 0;) if (c->all[i].hash == k.hash && c->all[i].len == k.len && memcmp(c->all[i].key, k.key, k.len) == 0) let_go(c, i);
    k.size = sizeof(Kept) + k.len + size_of(k.rows) + size_of(k.names);
    if (k.size > MOST_ONE) { free(k.key); lyn_free(k.rows); lyn_free(k.names); return; }
    int64_t now = now_ms();
    if (c->n == MOST || c->size + k.size > MOST_BYTES) for (size_t i = c->n; i-- > 0;) if (!counts(c, &c->all[i], now)) let_go(c, i);
    while (c->n == MOST || c->size + k.size > MOST_BYTES) { /* the one that waits longest goes */
        size_t old = 0;
        for (size_t i = 1; i < c->n; i++) if (c->all[i].used < c->all[old].used) old = i;
        let_go(c, old);
    }
    k.used = ++c->turn;
    c->size += k.size;
    c->all[c->n++] = k;
}

LynVal *lyn_db_try_cached(LynDb *db, int seconds, const char *sql, const LynVal *params) {
    if (!db || !sql || seconds <= 0) return lyn_db_try(db, sql, params);
    lyn_db_moved(db);
    pthread_mutex_lock(&db->mu);
    LynDbKind kind = lyn_db_kind(db);
    LynVal *names = in_transaction(db) || lyn_db_changed_connection(db) || !lyn_sql_is_read(kind, sql) ? NULL : lyn_sql_names(kind, sql, NULL);
    if (!names || (!db->remote && !db->sqlite_handle)) { pthread_mutex_unlock(&db->mu); lyn_free(names); return lyn_db_try(db, sql, params); }
    struct LynCached *c = db->cached;
    if (!c) {
        c = db->cached = (struct LynCached *)calloc(1, sizeof(struct LynCached));
        c->written = lyn_obj();
        c->open = lyn_obj();
    }
    LynBuf key;
    lynbuf_init(&key);
    put_key(&key, sql, params);
    uint64_t hash = hash_of(key.data, key.len);
    for (size_t i = 0; i < c->n; i++) {
        Kept *k = &c->all[i];
        if (k->hash != hash || k->len != key.len || memcmp(k->key, key.data, key.len) != 0) continue;
        if (!counts(c, k, now_ms())) { let_go(c, i); break; }
        k->used = ++c->turn;
        LynVal *rows = lyn_clone(k->rows);
        db->last_err[0] = '\0';
        pthread_mutex_unlock(&db->mu);
        lynbuf_free(&key);
        lyn_free(names);
        lyn_db_told(db, sql, params, rows);
        return rows;
    }
    Kept k = {0};
    k.asked = c->tick; /* before it is asked: what is written while it runs may be missing in it */
    k.wide = is_wide(db, names);
    pthread_mutex_unlock(&db->mu);
    LynVal *rows = lyn_db_try(db, sql, params);
    pthread_mutex_lock(&db->mu);
    k.len = key.len;
    k.key = lynbuf_steal(&key);
    k.hash = hash;
    k.names = names;
    k.until = now_ms() + (int64_t)seconds * 1000;
    k.rows = rows ? lyn_clone(rows) : NULL;
    if (rows && db->cached == c) keep(c, k);
    else { free(k.key); lyn_free(k.rows); lyn_free(k.names); }
    pthread_mutex_unlock(&db->mu);
    return rows;
}

LynVal *lyn_db_query_cached(LynDb *db, int seconds, const char *sql, const LynVal *params) {
    LynVal *rows = lyn_db_try_cached(db, seconds, sql, params);
    return rows ? rows : lyn_arr();
}
