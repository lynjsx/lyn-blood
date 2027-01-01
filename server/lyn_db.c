#define _POSIX_C_SOURCE 200809L
#include "lyn_db.h"
#include "lyn_project.h"
#include "lyn_cached.h"
#include "lyn_ready.h"
#include "lyn_remote.h"
#include "lyn_schema.h"
#include "lyn_tx.h"
#include "lyn_ascii.h"

#include <dirent.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static bool is_ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

/* Inspect SQL for FROM/JOIN (read) and INSERT INTO / UPDATE / DELETE FROM (write) */
static void detect_tables(LynDb *db, const char *sql) {
    if (!db || !db->hook || !sql) return;
    size_t len = strlen(sql);
    for (size_t i = 0; i < len; i++) {
        if (i > 0 && is_ident_char(sql[i - 1])) continue;
        bool is_write = false;
        size_t adv = 0;
        if (lyn_strncasecmp(sql + i, "INTO", 4) == 0 && !is_ident_char(sql[i + 4])) {
            is_write = true; adv = 4;
        } else if (lyn_strncasecmp(sql + i, "UPDATE", 6) == 0 && !is_ident_char(sql[i + 6])) {
            is_write = true; adv = 6;
        } else if (lyn_strncasecmp(sql + i, "DELETE", 6) == 0 && !is_ident_char(sql[i + 6])) {
            /* skip to FROM */
            const char *f = sql + i + 6;
            while (*f && isspace((unsigned char)*f)) f++;
            if (lyn_strncasecmp(f, "FROM", 4) == 0 && !is_ident_char(f[4])) {
                is_write = true; adv = (size_t)((f + 4) - (sql + i));
            }
        } else if (lyn_strncasecmp(sql + i, "FROM", 4) == 0 && !is_ident_char(sql[i + 4])) {
            is_write = false; adv = 4;
        } else if (lyn_strncasecmp(sql + i, "JOIN", 4) == 0 && !is_ident_char(sql[i + 4])) {
            is_write = false; adv = 4;
        }
        if (adv > 0) {
            size_t j = i + adv;
            while (j < len && isspace((unsigned char)sql[j])) j++;
            if (j < len && (sql[j] == '"' || sql[j] == '`' || sql[j] == '[')) j++;
            size_t st = j;
            while (j < len && is_ident_char(sql[j])) j++;
            if (j > st && j - st < 64) {
                char tbl[64];
                memcpy(tbl, sql + st, j - st);
                tbl[j - st] = '\0';
                if (lyn_strcasecmp(tbl, "sqlite_master") != 0 && lyn_strcasecmp(tbl, "information_schema") != 0 && lyn_strcasecmp(tbl, "SET") != 0 /* ON CONFLICT DO UPDATE SET */ && tbl[0] != '_') {
                    db->hook(tbl, is_write, db->hook_ud);
                }
            }
            i = j;
        }
    }
}

static bool file_at(const char *path, const char *more, int64_t id[2], uint64_t *seen) {
    char full[4200];
    struct stat st;
    if (snprintf(full, sizeof(full), "%s%s", path, more) >= (int)sizeof(full) || stat(full, &st) != 0) return false;
    id[0] = (int64_t)st.st_dev;
    id[1] = (int64_t)st.st_ino;
    if (seen) *seen = ((uint64_t)st.st_size * 1099511628211ULL) ^ (uint64_t)st.st_mtime;
    return true;
}

static bool same_file(const int64_t a[2], const int64_t b[2]) { return a[0] == b[0] && a[1] == b[1]; }

/* SQLite finds the -wal by its name. When a copy was moved to the place of a database whose -wal is still there, because another
 * process hasn't closed the old one yet or the app was killed, it would write the old one's changes into the copy, which is
 * damaged then. So <database>-lyn says which file the -wal was made for. */
static void note_wal(const LynDb *db) {
    char full[4200], text[120];
    if (snprintf(full, sizeof(full), "%s-lyn", db->path) >= (int)sizeof(full)) return;
    int n = snprintf(text, sizeof(text), "%lld %lld %lld %lld\n", (long long)db->file[0], (long long)db->file[1], (long long)db->wal[0], (long long)db->wal[1]);
    lyn_write_file_atomic(full, text, (size_t)n, 0644); /* no secret, and the server and a worker may run as two users */
}

/* The -wal and -shm of a file that isn't here any more go out of the way; changes that aren't in that file yet are kept */
static void put_away(const char *path) {
    char wal[4200], shm[4200], kept[4200];
    struct stat st;
    if (snprintf(kept, sizeof(kept), "%s-wal.old", path) >= (int)sizeof(kept)) return;
    snprintf(wal, sizeof(wal), "%s-wal", path);
    snprintf(shm, sizeof(shm), "%s-shm", path);
    unlink(shm); /* first: a -wal without it is read from its beginning */
    if (stat(wal, &st) != 0) return;
    if (st.st_size == 0) { unlink(wal); return; }
    if (rename(wal, kept) == 0) fprintf(stderr, "[lyn] The last changes of the database that was at %s before are in %s\n", path, kept);
}

static void leave_old_wal(const char *path) {
    int64_t file[2], wal[2];
    long long of[4];
    char full[4200];
    if (!file_at(path, "", file, NULL) || !file_at(path, "-wal", wal, NULL) || snprintf(full, sizeof(full), "%s-lyn", path) >= (int)sizeof(full)) return;
    char *text = lyn_read_file_alloc(full, NULL);
    bool other = text && sscanf(text, "%lld %lld %lld %lld", &of[0], &of[1], &of[2], &of[3]) == 4 && wal[0] == of[2] && wal[1] == of[3] && (file[0] != of[0] || file[1] != of[1]);
    free(text);
    if (other) put_away(path);
}

int lyn_db_look(const LynDb *db, uint64_t *seen) {
    int64_t now[2];
    if (!db || !db->file[1]) return 0; /* in memory */
    return !file_at(db->path, "", now, seen) ? -1 : same_file(now, db->file) ? 0 : 1;
}

static int refuse(void *u, int what, const char *a, const char *b, const char *c, const char *d) {
    (void)u; (void)what; (void)a; (void)b; (void)c; (void)d;
    return SQLITE_DENY;
}

void lyn_db_follow(LynDb *db) {
    int now = lyn_db_look(db, NULL);
    if (!db || !db->file[1]) return;
    if (now == 0) {
        int64_t was[2] = {db->wal[0], db->wal[1]};
        if (!file_at(db->path, "-wal", db->wal, NULL)) db->wal[1] = 0;
        else if (!same_file(was, db->wal)) note_wal(db);
    }
    if ((now != 0) == db->away) return;
    pthread_mutex_lock(&db->mu);
    db->away = now != 0;
    lyn_ready_drop(db);
    lyn_cached_note(db, NULL);
    sqlite3_set_authorizer((sqlite3 *)db->sqlite_handle, db->away ? refuse : NULL, NULL);
    pthread_mutex_unlock(&db->mu);
    fprintf(stderr, now == 0 ? "[lyn] The database file %s is back\n" : now > 0 ? "[lyn] Another file is at %s now: the one that was open isn't used any more\n"
                    : "[lyn] The database file %s is gone. Nothing is read or written until one is there\n", db->path);
}

/* What SQLite says, or that it isn't asked at all */
static const char *problem(const LynDb *db, const char *of_sqlite) {
    return db->away ? "The database file is gone, or another one is in its place" : of_sqlite;
}

/* What this statement goes to: a server, a file, or nothing that is open */
static bool usable(const LynDb *db, const char *sql) { return db && (db->sqlite_handle || db->remote) && sql; }

static LynDb *new_db(void) {
    LynDb *db = (LynDb *)calloc(1, sizeof(LynDb));
    pthread_mutex_init(&db->mu, NULL);
    db->query_log = lyn_arr();
    db->log_queries = true;
    return db;
}

LynDb *lyn_db_open(const char *path) {
    if (!path) path = ":memory:";
    if (strcmp(path, ":memory:") != 0) {
        const char *slash = strrchr(path, '/');
        if (slash && slash > path) {
            char *dir = lyn_strndup(path, (size_t)(slash - path));
            lyn_mkdir_p(dir);
            free(dir);
        }
    }
    bool in_file = strcmp(path, ":memory:") != 0;
    if (in_file) leave_old_wal(path);
    sqlite3 *h = NULL;
    if (sqlite3_open(path, &h) != SQLITE_OK) {
        if (h) sqlite3_close(h);
        return NULL;
    }
    sqlite3_busy_timeout(h, 5000);
    sqlite3_exec(h, "PRAGMA foreign_keys=ON", NULL, NULL, NULL);
    /* Two processes that open a new file at once: SQLite tells one of them at once that it's locked, without waiting */
    for (double t0 = now_ms(); sqlite3_exec(h, "PRAGMA journal_mode=WAL", NULL, NULL, NULL) == SQLITE_BUSY && now_ms() - t0 < 5000;) nanosleep(&(struct timespec){0, 20000000}, NULL);
    LynDb *db = new_db();
    db->sqlite_handle = h;
    db->path = lyn_strdup(path);
    if (in_file && file_at(path, "", db->file, NULL)) {
        sqlite3_exec(h, "SELECT 1 FROM sqlite_master LIMIT 1", NULL, NULL, NULL); /* the -wal is there from the first look on */
        if (file_at(path, "-wal", db->wal, NULL)) note_wal(db);
    }
    lyn_ready_look(db);
    return db;
}

LynDb *lyn_db_open_url(const char *url, char *why, size_t cap) {
    LynRemote *r = lyn_remote_new(url, why, cap);
    if (!r) return NULL;
    LynDone d;
    if (!lyn_remote_run(r, "SELECT 1", NULL, false, &d)) {
        snprintf(why, cap, "%s", r->why);
        lyn_remote_free(r);
        return NULL;
    }
    LynDb *db = new_db();
    db->remote = r;
    db->path = lyn_remote_shown(r);
    return db;
}

bool lyn_db_in_memory(const LynDb *db) { return !db || (!db->remote && (!db->path || strcmp(db->path, ":memory:") == 0)); }

void lyn_db_close(LynDb *db) {
    if (!db) return;
    lyn_tx_free(db);
    pthread_mutex_lock(&db->mu);
    lyn_remote_free(db->remote);
    db->remote = NULL;
    lyn_ready_free(db);
    lyn_cached_free(db);
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    bool left = h && lyn_db_look(db, NULL) != 0;
    if (left) { /* the file goes whole to wherever it was moved: SQLite leaves its last changes in the -wal then */
        sqlite3_set_authorizer(h, NULL, NULL);
        sqlite3_wal_checkpoint_v2(h, NULL, SQLITE_CHECKPOINT_TRUNCATE, NULL, NULL);
        int keep = 1; /* SQLite would delete the -wal by its name, and that may be the new file's by now */
        sqlite3_file_control(h, NULL, SQLITE_FCNTL_PERSIST_WAL, &keep);
    }
    if (h) sqlite3_close(h);
    int64_t wal[2];
    if (left && db->wal[1] && file_at(db->path, "-wal", wal, NULL) && same_file(wal, db->wal)) put_away(db->path);
    db->sqlite_handle = NULL;
    pthread_mutex_unlock(&db->mu);
    pthread_mutex_destroy(&db->mu);
    free(db->path);
    lyn_free(db->query_log);
    free(db);
}

void lyn_db_set_hook(LynDb *db, LynDbTableHook hook, void *ud) {
    if (!db) return;
    db->hook = hook;
    db->hook_ud = ud;
}

static void bind_params(sqlite3_stmt *stmt, const LynVal *params) {
    if (!params) return;
    if (params->type == LYN_ARR) {
        for (size_t i = 0; i < params->u.a.len; i++) {
            int idx = (int)i + 1;
            const LynVal *v = params->u.a.items[i];
            if (!v || v->type == LYN_NULL) sqlite3_bind_null(stmt, idx);
            else if (v->type == LYN_BOOL)  sqlite3_bind_int(stmt, idx, v->u.b ? 1 : 0);
            else if (v->type == LYN_INT)   sqlite3_bind_int64(stmt, idx, v->u.i);
            else if (v->type == LYN_DOUBLE) sqlite3_bind_double(stmt, idx, v->u.d);
            else if (v->type == LYN_STR && v->own & LYN_BYTES) sqlite3_bind_blob(stmt, idx, v->u.s.ptr, (int)v->u.s.len, SQLITE_TRANSIENT);
            else if (v->type == LYN_STR)   sqlite3_bind_text(stmt, idx, v->u.s.ptr, (int)v->u.s.len, SQLITE_TRANSIENT);
            else {
                char *js = lyn_json_stringify(v);
                sqlite3_bind_text(stmt, idx, js, -1, SQLITE_TRANSIENT);
                free(js);
            }
        }
    } else if (params->type == LYN_OBJ) {
        for (size_t i = 0; i < params->u.o.len; i++) {
            char pname[128];
            const char *k = params->u.o.entries[i].key;
            if (k[0] == ':' || k[0] == '@' || k[0] == '$') snprintf(pname, sizeof(pname), "%s", k);
            else snprintf(pname, sizeof(pname), ":%s", k);
            int idx = sqlite3_bind_parameter_index(stmt, pname);
            if (idx <= 0) continue;
            const LynVal *v = params->u.o.entries[i].val;
            if (!v || v->type == LYN_NULL) sqlite3_bind_null(stmt, idx);
            else if (v->type == LYN_BOOL)  sqlite3_bind_int(stmt, idx, v->u.b ? 1 : 0);
            else if (v->type == LYN_INT)   sqlite3_bind_int64(stmt, idx, v->u.i);
            else if (v->type == LYN_DOUBLE) sqlite3_bind_double(stmt, idx, v->u.d);
            else if (v->type == LYN_STR && v->own & LYN_BYTES) sqlite3_bind_blob(stmt, idx, v->u.s.ptr, (int)v->u.s.len, SQLITE_TRANSIENT);
            else if (v->type == LYN_STR)   sqlite3_bind_text(stmt, idx, v->u.s.ptr, (int)v->u.s.len, SQLITE_TRANSIENT);
            else {
                char *js = lyn_json_stringify(v);
                sqlite3_bind_text(stmt, idx, js, -1, SQLITE_TRANSIENT);
                free(js);
            }
        }
    }
}

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (double)t.tv_sec + (double)(t.tv_nsec / 1000000) / 1000.0;
}

size_t lyn_utf8_bytes(const char *s, size_t len, size_t characters) {
    size_t i = 0;
    while (i < len && (((unsigned char)s[i] & 0xC0) == 0x80 || characters-- > 0)) i++;
    return i;
}

/* A text, or the start of one that is too long to be kept */
static LynVal *start_of(const char *s, size_t len, size_t most) {
    if (len <= most) return lyn_strn(s, len);
    while (most > 0 && ((unsigned char)s[most] & 0xC0) == 0x80) most--; /* whole characters */
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_append(&b, s, most);
    lynbuf_puts(&b, "\xE2\x80\xA6");
    LynVal *v = lyn_strn(b.data, b.len);
    lynbuf_free(&b);
    return v;
}

/* Studio's profiler: the last statements, with their values and how many rows they gave or changed */
enum { SQL_KEPT = LYN_SQL_SHOWN + 1000, VALUE_KEPT = 2000 };
static void record_query(LynDb *db, const char *sql, const LynVal *params, int64_t rows, double elapsed_ms) {
    if (!db->log_queries || !db->query_log) return;
    LynVal *all = db->query_log;
    if (lyn_arr_len(all) >= 400) { /* the older half goes */
        for (size_t i = 0; i < 200; i++) lyn_free(all->u.a.items[i]);
        all->u.a.len -= 200;
        memmove(all->u.a.items, all->u.a.items + 200, all->u.a.len * sizeof(LynVal *));
    }
    LynVal *entry = lyn_obj();
    LynVal *values = lyn_arr();
    for (size_t i = 0; params && params->type == LYN_ARR && i < params->u.a.len; i++) {
        const LynVal *v = params->u.a.items[i];
        lyn_arr_push(values, v && v->type == LYN_STR ? start_of(v->u.s.ptr, v->u.s.len, VALUE_KEPT) : lyn_clone(v));
    }
    size_t len = strlen(sql);
    lyn_obj_set(entry, "sql", lyn_strn(sql, lyn_utf8_bytes(sql, len, SQL_KEPT)));
    lyn_obj_set_bool(entry, "cut", lyn_utf8_bytes(sql, len, LYN_SQL_SHOWN) < len); /* what its values are for isn't known then */
    lyn_obj_set(entry, "bindings", values);
    lyn_obj_set_int(entry, "rows", rows);
    lyn_obj_set_double(entry, "ms", elapsed_ms);
    lyn_obj_set_double(entry, "time", now_s());
    lyn_arr_push(all, entry);
    db->query_count++;
}

size_t lyn_db_logged(LynDb *db) {
    if (!db) return 0;
    pthread_mutex_lock(&db->mu);
    size_t n = db->query_count;
    pthread_mutex_unlock(&db->mu);
    return n;
}

LynVal *lyn_db_log_since(LynDb *db, size_t from, size_t most, size_t *made, double *ms) {
    LynVal *out = lyn_arr();
    *made = 0;
    *ms = 0;
    if (!db) return out;
    pthread_mutex_lock(&db->mu);
    *made = db->log_queries ? db->query_count - from : 0;
    size_t len = lyn_arr_len(db->query_log), first = *made < len ? len - *made : 0;
    for (size_t i = first; *made && i < len; i++) {
        const LynVal *q = lyn_arr_get(db->query_log, i);
        *ms += lyn_obj_get_double(q, "ms", 0.0);
        if (i < first + most) lyn_arr_push(out, lyn_clone(q));
    }
    pthread_mutex_unlock(&db->mu);
    return out;
}

/* A failed statement is always in the server's log; the visitor never sees its text */
static void db_failed(LynDb *db, const char *msg, const char *sql) {
    snprintf(db->last_err, sizeof(db->last_err), "%s", msg);
    db->failures++;
    char one_line[200];
    size_t i = 0;
    for (; sql[i] && i + 1 < sizeof(one_line); i++) one_line[i] = (unsigned char)sql[i] < 0x20 ? ' ' : sql[i];
    one_line[i] = '\0';
    if (db->quiet) return;
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%s in: ", msg);
    bool secret = lyn_db_names_a_secret(sql), in = false;
    for (const char *p = one_line; *p; p++) { /* its texts may be the secret's */
        if (*p == '\'') in = !in;
        if (!secret || !in || *p == '\'') lynbuf_putc(&b, *p);
        if (secret && in && *p == '\'') lynbuf_puts(&b, "...");
    }
    char *shown = db->mask ? db->mask(db->mask_with, b.data) : lyn_strdup(b.data);
    fprintf(stderr, "[lyn] SQL: %s\n", shown);
    free(shown);
    lynbuf_free(&b);
}

/* The same two for a server */
static bool remote_run(LynDb *db, const char *sql, const LynVal *params, bool rows, LynDone *done) {
    pthread_mutex_lock(&db->mu);
    double t0 = now_ms();
    db->last_err[0] = '\0';
    db->ran++;
    bool ok = lyn_remote_run(db->remote, sql, params, rows, done);
    if (!ok) db_failed(db, db->remote->why, sql);
    else record_query(db, sql, params, done->rows && lyn_arr_len(done->rows) ? (int64_t)lyn_arr_len(done->rows) : done->changed, now_ms() - t0);
    db->remote->changed = done->changed;
    lyn_cached_note(db, sql);
    pthread_mutex_unlock(&db->mu);
    if (ok) detect_tables(db, sql);
    return ok;
}

/* *ok turns false when it fails; then the rows are those read before */
static LynVal *query(LynDb *db, const char *sql, const LynVal *params, bool *ok) {
    if (!usable(db, sql)) { *ok = false; return lyn_arr(); }
    if (db->remote) {
        LynDone d;
        if (!remote_run(db, sql, params, true, &d)) *ok = false;
        return d.rows;
    }
    pthread_mutex_lock(&db->mu);
    double t0 = now_ms();
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    sqlite3_stmt *stmt = NULL;
    const char *rest = NULL;
    LynVal *rows = lyn_arr();
    db->last_err[0] = '\0';
    db->ran++;

    if (lyn_ready_take(db, sql, &stmt, &rest) != SQLITE_OK) {
        db_failed(db, problem(db, sqlite3_errmsg(h)), sql);
        *ok = false;
        pthread_mutex_unlock(&db->mu);
        return rows;
    }
    lyn_ready_note(db, sql);
    bind_params(stmt, params);
    int step;
    while ((step = sqlite3_step(stmt)) == SQLITE_ROW) {
        LynVal *row = lyn_obj();
        const int ncols = sqlite3_column_count(stmt); /* (now: a table may have got one since the statement was prepared) */
        for (int c = 0; c < ncols; c++) {
            const char *name = sqlite3_column_name(stmt, c);
            int ct = sqlite3_column_type(stmt, c);
            if (ct == SQLITE_NULL) lyn_obj_set(row, name, lyn_null());
            else if (ct == SQLITE_INTEGER) lyn_obj_set_int(row, name, sqlite3_column_int64(stmt, c));
            else if (ct == SQLITE_FLOAT)   lyn_obj_set_double(row, name, sqlite3_column_double(stmt, c));
            else {
                const char *txt = (const char *)sqlite3_column_text(stmt, c);
                int bytes = sqlite3_column_bytes(stmt, c);
                lyn_obj_set(row, name, ct == SQLITE_BLOB ? lyn_bytes(txt ? txt : "", (size_t)bytes) : lyn_strn(txt ? txt : "", (size_t)bytes));
            }
        }
        lyn_arr_push(rows, row);
    }
    if (step != SQLITE_DONE) { db_failed(db, problem(db, sqlite3_errmsg(h)), sql); *ok = false; }
    lyn_ready_give(db, stmt, step != SQLITE_DONE);
    lyn_cached_note(db, sql);
    record_query(db, sql, params, (int64_t)lyn_arr_len(rows), now_ms() - t0);
    pthread_mutex_unlock(&db->mu);
    detect_tables(db, sql);
    return rows;
}

LynVal *lyn_db_query(LynDb *db, const char *sql, const LynVal *params) {
    bool ok = true;
    return query(db, sql, params, &ok);
}

LynVal *lyn_db_try(LynDb *db, const char *sql, const LynVal *params) {
    bool ok = true;
    LynVal *rows = query(db, sql, params, &ok);
    if (ok) return rows;
    lyn_free(rows);
    return NULL;
}

LynVal *lyn_db_query_one(LynDb *db, const char *sql, const LynVal *params) {
    LynVal *rows = lyn_db_query(db, sql, params);
    LynVal *first = NULL;
    if (lyn_arr_len(rows) > 0) first = lyn_clone(lyn_arr_get(rows, 0));
    lyn_free(rows);
    return first;
}

int64_t lyn_db_exec(LynDb *db, const char *sql, const LynVal *params) {
    if (!usable(db, sql)) return -1;
    if (db->remote) {
        LynDone d;
        if (!params && lyn_sql_is_more(db->remote->kind, sql)) return lyn_db_exec_script(db, sql) ? 0 : -1;
        return remote_run(db, sql, params, false, &d) ? d.changed : -1;
    }
    pthread_mutex_lock(&db->mu);
    double t0 = now_ms();
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    sqlite3_stmt *stmt = NULL;
    db->last_err[0] = '\0';
    db->ran++;

    const char *rest = NULL;
    if (lyn_ready_take(db, sql, &stmt, &rest) != SQLITE_OK) {
        db_failed(db, problem(db, sqlite3_errmsg(h)), sql);
        pthread_mutex_unlock(&db->mu);
        return -1;
    }
    while (rest && isspace((unsigned char)*rest)) rest++;
    if (rest && *rest) {
        sqlite3_finalize(stmt);
        if (params) db_failed(db, "only one statement can have parameters", sql);
        pthread_mutex_unlock(&db->mu);
        return !params && lyn_db_exec_script(db, sql) ? 0 : -1;
    }
    lyn_ready_note(db, sql);
    bind_params(stmt, params);
    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        db_failed(db, problem(db, sqlite3_errmsg(h)), sql);
        lyn_ready_give(db, stmt, true);
        lyn_cached_note(db, sql);
        pthread_mutex_unlock(&db->mu);
        return -1;
    }
    int64_t ch = sqlite3_changes(h);
    lyn_ready_give(db, stmt, false);
    lyn_cached_note(db, sql);
    record_query(db, sql, params, ch, now_ms() - t0);
    pthread_mutex_unlock(&db->mu);
    detect_tables(db, sql);
    return ch;
}

bool lyn_db_exec_script(LynDb *db, const char *sql) {
    if (!usable(db, sql)) return false;
    pthread_mutex_lock(&db->mu);
    if (db->remote) {
        db->last_err[0] = '\0';
        bool ok = lyn_remote_script(db->remote, sql, NULL);
        lyn_cached_note(db, NULL);
        if (!ok) db_failed(db, db->remote->why, sql);
        pthread_mutex_unlock(&db->mu);
        if (ok) detect_tables(db, sql);
        return ok;
    }
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    char *err = NULL;
    lyn_ready_note(db, sql);
    int rc = sqlite3_exec(h, sql, NULL, NULL, &err);
    lyn_cached_note(db, NULL);
    if (err) {
        db_failed(db, problem(db, err), sql);
        sqlite3_free(err);
    }
    pthread_mutex_unlock(&db->mu);
    if (rc == SQLITE_OK) detect_tables(db, sql);
    return rc == SQLITE_OK;
}

int64_t lyn_db_last_insert_id(LynDb *db) {
    if (!usable(db, "")) return 0;
    pthread_mutex_lock(&db->mu);
    if (db->remote) {
        LynRemote *r = db->remote;
        int64_t id = r->id;
        if (r->kind == LYN_PGSQL) { /* it says no before a sequence was used, and that must not end the transaction */
            LynDone d;
            bool open = r->open && !r->failed;
            id = 0;
            if (open) lyn_remote_run(r, "SAVEPOINT lyn_id", NULL, false, &d);
            if (lyn_remote_run(r, "SELECT lastval() AS id", NULL, true, &d)) id = lyn_obj_get_int(lyn_arr_get(d.rows, 0), "id", 0);
            lyn_free(d.rows);
            if (open) lyn_remote_run(r, "ROLLBACK TO SAVEPOINT lyn_id", NULL, false, &d);
        }
        pthread_mutex_unlock(&db->mu);
        return id;
    }
    int64_t id = sqlite3_last_insert_rowid((sqlite3 *)db->sqlite_handle);
    pthread_mutex_unlock(&db->mu);
    return id;
}

int64_t lyn_db_changes(LynDb *db) {
    if (!usable(db, "")) return 0;
    pthread_mutex_lock(&db->mu);
    int64_t c = db->remote ? db->remote->changed : sqlite3_changes((sqlite3 *)db->sqlite_handle);
    pthread_mutex_unlock(&db->mu);
    return c;
}

bool lyn_db_undo(LynDb *db) {
    if (!usable(db, "")) return false;
    pthread_mutex_lock(&db->mu);
    bool open = db->remote ? lyn_remote_end(db->remote) : !sqlite3_get_autocommit((sqlite3 *)db->sqlite_handle);
    if (open && !db->remote) sqlite3_exec((sqlite3 *)db->sqlite_handle, "ROLLBACK", NULL, NULL, NULL);
    if (open) lyn_cached_undo(db);
    pthread_mutex_unlock(&db->mu);
    lyn_tx_forget(db);
    return open;
}

/* Work that was begun and not committed must not leak into the next visitor's request, which uses the same connection, and
 * neither must anything else that the connection remembers */
bool lyn_db_end_request(LynDb *db) {
    if (!usable(db, "")) return false;
    bool open = lyn_db_undo(db);
    pthread_mutex_lock(&db->mu);
    if (db->remote) lyn_remote_clean(db->remote); else if (!db->away) lyn_ready_clean(db);
    pthread_mutex_unlock(&db->mu);
    return open;
}

bool lyn_db_changed_connection(const LynDb *db) { return db->remote ? db->remote->stays != 0 : lyn_ready_stays(db); }

void lyn_db_moved(LynDb *db) { if (!db->remote) lyn_db_follow(db); }

void lyn_db_told(LynDb *db, const char *sql, const LynVal *params, const LynVal *rows) {
    pthread_mutex_lock(&db->mu);
    record_query(db, sql, params, (int64_t)lyn_arr_len(rows), 0);
    pthread_mutex_unlock(&db->mu);
    detect_tables(db, sql);
}

void lyn_db_setup(LynDb *db, bool begins) {
    if (!usable(db, "")) return;
    if (begins) lyn_db_end_request(db); /* (a migration may have set something) */
    pthread_mutex_lock(&db->mu);
    if (db->remote) lyn_remote_setup(db->remote, begins);
    else if (!begins) lyn_ready_look(db);
    pthread_mutex_unlock(&db->mu);
}

/* A column that holds a secret: never in exports, Studio, the console or the signed-in user's data */
bool lyn_db_is_secret_column(const char *name) {
    static const char *const PARTS[] = {"password","passwd","pass_hash","pin_hash","secret","token","api_key","private_key","otp","salt",NULL};
    char low[128];
    size_t i = 0;
    for (; name && name[i] && i + 1 < sizeof(low); i++) low[i] = (char)tolower((unsigned char)name[i]);
    low[i] = '\0';
    for (int k = 0; PARTS[k]; k++) if (strstr(low, PARTS[k])) return true;
    return false;
}

void lyn_db_drop_secrets(LynVal *row) {
    if (!row) return;
    if (row->type == LYN_ARR) {
        for (size_t i = 0; i < row->u.a.len; i++) lyn_db_drop_secrets(row->u.a.items[i]);
    } else if (row->type == LYN_OBJ) {
        for (size_t i = row->u.o.len; i-- > 0;) {
            if (lyn_db_is_secret_column(row->u.o.entries[i].key)) {
                char *k = lyn_strdup(row->u.o.entries[i].key);
                lyn_obj_del(row, k);
                free(k);
            }
        }
    }
}

bool lyn_db_in_transaction(LynDb *db) {
    if (!usable(db, "")) return false;
    pthread_mutex_lock(&db->mu);
    bool open = db->remote ? lyn_remote_in_transaction(db->remote) : !sqlite3_get_autocommit((sqlite3 *)db->sqlite_handle);
    pthread_mutex_unlock(&db->mu);
    return open;
}

/* The lock for writing at once: two that both read first and then write would fail instead of waiting */
const char *lyn_db_begin_sql(const LynDb *db) { LynDbKind k = lyn_db_kind(db); return k == LYN_SQLITE ? "BEGIN IMMEDIATE" : k == LYN_PGSQL ? "BEGIN" : "START TRANSACTION"; }

/* Where a server's own tables of tables are asked: only for the tables that a name without its schema means */
#define HERE_PG "table_schema = ANY (current_schemas(false))"
#define HERE_MY "TABLE_SCHEMA = DATABASE()"
static bool of_mysql(const LynDb *db) { return lyn_db_kind(db) == LYN_MYSQL; }

bool lyn_db_has_table(LynDb *db, const char *table) {
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_str(table));
    LynVal *r = lyn_db_try(db, !db || !db->remote ? "SELECT 1 AS there FROM sqlite_master WHERE type IN ('table', 'view') AND name = ? COLLATE NOCASE"
        : of_mysql(db) ? "SELECT 1 AS there FROM information_schema.TABLES WHERE " HERE_MY " AND TABLE_NAME = ?" : "SELECT 1 AS there FROM information_schema.tables WHERE " HERE_PG " AND table_name = ?", p);
    bool there = lyn_arr_len(r) > 0;
    lyn_free(r);
    lyn_free(p);
    return there;
}

bool lyn_db_has_index(LynDb *db, const char *table, const char *index) {
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_str(table));
    lyn_arr_push(p, lyn_str(index));
    LynVal *r = lyn_db_try(db, !db || !db->remote ? "SELECT 1 AS there FROM sqlite_master WHERE type = 'index' AND tbl_name = ? COLLATE NOCASE AND name = ? COLLATE NOCASE"
        : of_mysql(db) ? "SELECT 1 AS there FROM information_schema.STATISTICS WHERE " HERE_MY " AND TABLE_NAME = ? AND INDEX_NAME = ? LIMIT 1"
        : "SELECT 1 AS there FROM pg_indexes WHERE schemaname = ANY (current_schemas(false)) AND tablename = ? AND indexname = ?", p);
    bool there = lyn_arr_len(r) > 0;
    lyn_free(r);
    lyn_free(p);
    return there;
}

LynVal *lyn_db_tables(LynDb *db) {
    LynVal *rows = lyn_db_query(db, !db || !db->remote ? "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name"
        : of_mysql(db) ? "SELECT TABLE_NAME AS name FROM information_schema.TABLES WHERE " HERE_MY " AND TABLE_TYPE = 'BASE TABLE' ORDER BY TABLE_NAME"
        : "SELECT table_name AS name FROM information_schema.tables WHERE " HERE_PG " AND table_type = 'BASE TABLE' ORDER BY table_name", NULL);
    LynVal *out = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        lyn_arr_push(out, lyn_str(lyn_obj_get_str(lyn_arr_get(rows, i), "name", "")));
    }
    lyn_free(rows);
    return out;
}

bool lyn_db_unreadable(LynDb *db) {
    LynVal *r = db ? lyn_db_try(db, db->remote ? "SELECT 1" : "SELECT 1 FROM sqlite_master LIMIT 1", NULL) : NULL;
    lyn_free(r);
    return db && !r;
}

LynVal *lyn_db_table_info(LynDb *db, const char *table) {
    if (!table) return lyn_arr();
    /* the name as a value, not as a part of the SQL: it may be any text */
    LynVal *name = lyn_arr();
    lyn_arr_push(name, lyn_str(table));
    LynVal *cols = lyn_db_query(db, !db || !db->remote ? "SELECT * FROM pragma_table_info(?)"
        : of_mysql(db) ? "SELECT ORDINAL_POSITION - 1 AS cid, COLUMN_NAME AS name, UPPER(COLUMN_TYPE) AS type, CASE WHEN IS_NULLABLE = 'NO' THEN 1 ELSE 0 END AS \"notnull\", COLUMN_DEFAULT AS dflt_value, "
                         "CASE WHEN COLUMN_KEY = 'PRI' THEN COALESCE((SELECT MAX(k.ORDINAL_POSITION) FROM information_schema.KEY_COLUMN_USAGE k WHERE k.TABLE_SCHEMA = c.TABLE_SCHEMA AND k.TABLE_NAME = c.TABLE_NAME "
                         "AND k.CONSTRAINT_NAME = 'PRIMARY' AND k.COLUMN_NAME = c.COLUMN_NAME), 1) ELSE 0 END AS pk "
                         "FROM information_schema.COLUMNS c WHERE c." HERE_MY " AND c.TABLE_NAME = ? ORDER BY ORDINAL_POSITION"
        : "SELECT a.attnum - 1 AS cid, a.attname AS name, UPPER(format_type(a.atttypid, a.atttypmod)) AS type, CASE WHEN a.attnotnull THEN 1 ELSE 0 END AS \"notnull\", pg_get_expr(d.adbin, d.adrelid) AS dflt_value, "
          "COALESCE((SELECT s + 1 FROM generate_series(0, i.indnatts - 1) s WHERE i.indkey[s] = a.attnum), 0) AS pk "
          "FROM pg_attribute a JOIN pg_class c ON c.oid = a.attrelid LEFT JOIN pg_attrdef d ON d.adrelid = a.attrelid AND d.adnum = a.attnum LEFT JOIN pg_index i ON i.indrelid = c.oid AND i.indisprimary "
          "WHERE c.oid = to_regclass(quote_ident(?)) AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum", name);
    lyn_free(name);
    return cols;
}

static bool has_secret_column(LynDb *db, const char *table) {
    if (db->remote) {
        LynVal *cols = lyn_db_table_info(db, table);
        bool any = false;
        for (size_t i = 0; i < lyn_arr_len(cols); i++) any = any || lyn_db_is_secret_column(lyn_obj_get_str(lyn_arr_get(cols, i), "name", ""));
        lyn_free(cols);
        return any;
    }
    sqlite3_stmt *st = NULL;
    bool yes = false;
    if (sqlite3_prepare_v2((sqlite3 *)db->sqlite_handle, "SELECT name FROM pragma_table_info(?)", -1, &st, NULL) != SQLITE_OK) return true;
    sqlite3_bind_text(st, 1, table, -1, SQLITE_TRANSIENT);
    while (!yes && sqlite3_step(st) == SQLITE_ROW) yes = lyn_db_is_secret_column((const char *)sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    return yes;
}

bool lyn_db_fills_a_secret(LynDb *db, const char *sql) {
    if (!usable(db, sql)) return false;
    int into = 0;
    for (const char *p = sql; *p; p++) {
        if (lyn_strncasecmp(p, "INTO", 4) != 0 || is_ident_char(p[4]) || (p > sql && is_ident_char(p[-1]))) continue;
        if (++into > 20) return true; /* no statement that somebody wrote: not read any further, so nothing of it is shown */
        const char *s = p + 4;
        LynBuf name;
        lynbuf_init(&name);
        for (;;) { /* main.accounts, "accounts", [accounts] or `accounts` */
            while (isspace((unsigned char)*s)) s++;
            char end = *s == '"' || *s == '`' ? *s : *s == '[' ? ']' : '\0';
            lynbuf_clear(&name);
            if (end) for (s++; *s && (*s != end || (end != ']' && s[1] == end)); s++) { if (*s == end) s++; lynbuf_putc(&name, *s); }
            else while (is_ident_char(*s) || (unsigned char)*s >= 0x80) lynbuf_putc(&name, *s++);
            if (end && *s) s++;
            while (isspace((unsigned char)*s)) s++;
            if (*s != '.') break;
            s++;
        }
        bool secret = *s != '(' && (!name.len || has_secret_column(db, name.data)); /* no name: something in between, such as a comment */
        lynbuf_free(&name);
        if (secret) return true;
    }
    return false;
}

bool lyn_db_names_a_secret(const char *sql) {
    for (const char *p = sql; *p;) {
        size_t n = 0;
        while (is_ident_char(p[n])) n++;
        if (n) {
            char word[96];
            snprintf(word, sizeof(word), "%.*s", (int)(n < 95 ? n : 95), p);
            if (lyn_db_is_secret_column(word) || lyn_strcasecmp(word, "lyn_sessions") == 0) return true;
        }
        p += n ? n : 1;
    }
    return false;
}

/* The next name in a statement, with or without quotes; not in 'texts' and comments. false: there is no more */
static bool next_name(const char **at, LynBuf *name) {
    const char *s = *at;
    lynbuf_clear(name);
    for (; *s; s++) {
        if (*s == '\'') { while (*++s && *s != '\'') {} if (!*s) break; continue; }
        if (*s == '-' && s[1] == '-') { while (*s && *s != '\n') s++; if (!*s) break; continue; }
        if (*s == '/' && s[1] == '*') { const char *e = strstr(s + 2, "*/"); if (!e) break; s = e + 1; continue; }
        char end = *s == '"' || *s == '`' ? *s : *s == '[' ? ']' : '\0';
        if (end) {
            for (s++; *s && (*s != end || (end != ']' && s[1] == end)); s++) { if (*s == end) s++; lynbuf_putc(name, *s); }
            *at = *s ? s + 1 : s;
            return true;
        }
        if (is_ident_char(*s) || (unsigned char)*s >= 0x80) {
            while (is_ident_char(*s) || (unsigned char)*s >= 0x80) lynbuf_putc(name, *s++);
            *at = s;
            return true;
        }
    }
    return false;
}

/* Is there a place that takes all columns of a table, and nothing says which one a value is for: a * in brackets (not
 * COUNT(*)), in INSERT ... SELECT * and in UNION, or x IN accounts? */
static bool takes_all_columns(const char *sql) {
    int deep = 0;
    bool star = false, other = false; /* a * outside of brackets; what makes that one count */
    LynBuf name;
    lynbuf_init(&name);
    for (const char *p = sql; *p;) {
        if (*p == '(') { deep++; p++; continue; }
        if (*p == ')') { deep--; p++; continue; }
        if (*p == '*') {
            const char *a = p, *b = p + 1;
            while (a > sql && isspace((unsigned char)a[-1])) a--;
            while (isspace((unsigned char)*b)) b++;
            /* a list of columns, and no product */
            bool list = a > sql && (a[-1] == '.' || a[-1] == ',' || a[-1] == '/' || isalpha((unsigned char)a[-1])) && (!*b || strchr(",);/", *b) || lyn_strncasecmp(b, "FROM", 4) == 0);
            if (list && deep) { lynbuf_free(&name); return true; }
            star = star || list;
            p++;
            continue;
        }
        const char *next = p;
        if (*p != '\'' && *p != '"' && *p != '`' && *p != '[' && !(*p == '-' && p[1] == '-') && !(*p == '/' && p[1] == '*') && !is_ident_char(*p) && (unsigned char)*p < 0x80) { p++; continue; }
        if (!next_name(&next, &name)) break;
        /* (a text or a comment was skipped: what stands behind it is read next, and not only its name) */
        if (*p == '\'' || (*p == '-' && p[1] == '-') || (*p == '/' && p[1] == '*')) {
            if (*p == '\'') { while (*++p && *p != '\'') {} if (*p) p++; }
            else if (*p == '-') while (*p && *p != '\n') p++;
            else { p = strstr(p + 2, "*/"); if (!p) break; p += 2; }
            continue;
        }
        static const char *const MORE[] = {"INSERT", "REPLACE", "UNION", "INTERSECT", "EXCEPT", "WITH", NULL};
        for (int i = 0; MORE[i]; i++) other = other || (is_ident_char(*p) && lyn_strcasecmp(name.data, MORE[i]) == 0);
        if (is_ident_char(*p) && lyn_strcasecmp(name.data, "IN") == 0) {
            while (isspace((unsigned char)*next)) next++;
            if (*next && *next != '(') { lynbuf_free(&name); return true; }
        }
        p = next;
    }
    lynbuf_free(&name);
    return star && other;
}

static bool reads_a_secret(LynDb *db, const char *sql, bool all, int deep) {
    all = all || takes_all_columns(sql);
    LynBuf name;
    lynbuf_init(&name);
    bool yes = false;
    int names = 0;
    for (const char *p = sql; !yes && next_name(&p, &name);) {
        if (!name.len) continue;
        if (++names > 2000 || deep > 5) { yes = true; break; } /* no statement that somebody wrote */
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2((sqlite3 *)db->sqlite_handle, "SELECT type, sql FROM (SELECT * FROM sqlite_master UNION ALL SELECT * FROM sqlite_temp_master) WHERE type IN ('table', 'view') AND name = ? COLLATE NOCASE", -1, &st, NULL) != SQLITE_OK) { yes = true; break; }
        sqlite3_bind_text(st, 1, name.data, -1, SQLITE_TRANSIENT);
        char *view = NULL;
        bool table = false;
        if (sqlite3_step(st) == SQLITE_ROW) {
            const char *type = (const char *)sqlite3_column_text(st, 0), *text = (const char *)sqlite3_column_text(st, 1);
            if (type && *type == 'v') view = lyn_strdup(text ? text : ""); else table = true;
        }
        sqlite3_finalize(st);
        if (table) yes = all && has_secret_column(db, name.data);
        else if (view) { /* it may give the secret another name, also with CREATE VIEW v (a, b) AS SELECT * */
            const char *as = view, *q = view;
            LynBuf w;
            lynbuf_init(&w);
            while (next_name(&q, &w)) if (lyn_strcasecmp(w.data, "AS") == 0) { as = q; break; } /* not its own name: that is a view again */
            lynbuf_free(&w);
            yes = lyn_db_names_a_secret(view) || reads_a_secret(db, as, all || strchr(as, '*') != NULL, deep + 1);
        }
        free(view);
    }
    lynbuf_free(&name);
    return yes;
}

bool lyn_db_reads_a_secret(LynDb *db, const char *sql) {
    if (!usable(db, sql)) return false;
    if (db->remote) { /* the same question to a server; what a view shows isn't looked up: it may be anything */
        if (!takes_all_columns(sql)) return false;
        LynBuf name;
        lynbuf_init(&name);
        bool yes = false;
        int names = 0;
        for (const char *p = sql; !yes && next_name(&p, &name);) {
            if (!name.len) continue;
            yes = ++names > 200 || has_secret_column(db, name.data);
        }
        lynbuf_free(&name);
        return yes;
    }
    pthread_mutex_lock(&db->mu);
    bool yes = reads_a_secret(db, sql, false, 0);
    pthread_mutex_unlock(&db->mu);
    return yes;
}

/* One that SQLite takes without quotes */
static bool plain_name(const char *name) {
    size_t n = 0;
    while (name && is_ident_char(name[n])) n++;
    return n && !name[n] && !isdigit((unsigned char)name[0]) && !sqlite3_keyword_check(name, (int)n);
}

char *lyn_db_name(const char *name) {
    if (!name) name = "";
    if (plain_name(name)) return lyn_strdup(name);
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_putc(&b, '"');
    for (const char *p = name; *p; p++) { if (*p == '"') lynbuf_putc(&b, '"'); lynbuf_putc(&b, *p); }
    lynbuf_putc(&b, '"');
    return lynbuf_steal(&b);
}

LynDbKind lyn_db_kind(const LynDb *db) { return db && db->remote ? db->remote->kind : LYN_SQLITE; }

char *lyn_db_quote(const LynDb *db, const char *name) {
    const bool file = lyn_db_kind(db) == LYN_SQLITE;
    /* SQLite takes "nmae" for a text when there is no such column, and finds nothing without a word; `nmae` is an error */
    const char by = file ? '`' : '"';
    if (file && plain_name(name)) return lyn_strdup(name);
    LynBuf b; /* on a server always: each has words of its own, and PostgreSQL reads Name as name */
    lynbuf_init(&b);
    lynbuf_putc(&b, by);
    for (const char *p = name ? name : ""; *p; p++) { if (*p == by) lynbuf_putc(&b, by); lynbuf_putc(&b, *p); }
    lynbuf_putc(&b, by);
    return lynbuf_steal(&b);
}

int64_t lyn_db_insert(LynDb *db, const char *sql, const LynVal *params, const char *id) {
    if (lyn_db_kind(db) != LYN_PGSQL) return lyn_db_exec(db, sql, params) < 0 ? -1 : lyn_db_last_insert_id(db);
    LynBuf b;
    lynbuf_init(&b);
    char *col = lyn_db_quote(db, id && *id ? id : "id");
    lynbuf_appendf(&b, "%s RETURNING %s AS id", sql, col);
    free(col);
    LynVal *rows = lyn_db_try(db, b.data, params);
    int64_t got = rows ? lyn_obj_get_int(lyn_arr_get(rows, 0), "id", 0) : -1;
    lynbuf_free(&b);
    lyn_free(rows);
    return got;
}

/* ---------------- Migrations ---------------- */

bool lyn_migrator_init(LynDb *db) {
    return lyn_own_script(db,
        "CREATE TABLE IF NOT EXISTS _lyn_migrations ("
        "id TEXT PRIMARY KEY, batch INTEGER NOT NULL, applied_at TEXT NOT NULL)");
}

/* What datetime('now') says in SQLite */
static LynVal *utc_now(void) {
    char room[32];
    time_t t = time(NULL);
    struct tm tm;
    strftime(room, sizeof(room), "%Y-%m-%d %H:%M:%S", gmtime_r(&t, &tm));
    return lyn_str(room);
}

int lyn_migrator_run(LynDb *db, const LynMigration *migs, size_t count) {
    if (!lyn_migrator_init(db)) return -1;
    LynVal *row = lyn_db_query_one(db, "SELECT COALESCE(MAX(batch), 0) AS b FROM _lyn_migrations", NULL);
    int64_t batch = row ? lyn_obj_get_int(row, "b", 0) + 1 : 1;
    lyn_free(row);
    int applied = 0;
    for (size_t i = 0; i < count; i++) {
        LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_str(migs[i].id));
        LynVal *ex = lyn_db_query_one(db, "SELECT id FROM _lyn_migrations WHERE id = ?", p);
        lyn_free(p);
        if (ex) { lyn_free(ex); continue; }
        if (!lyn_db_exec_script(db, migs[i].up_sql)) return -1;
        LynVal *ins = lyn_arr();
        lyn_arr_push(ins, lyn_str(migs[i].id));
        lyn_arr_push(ins, lyn_int(batch));
        lyn_arr_push(ins, utc_now());
        lyn_db_exec(db, "INSERT INTO _lyn_migrations (id, batch, applied_at) VALUES (?, ?, ?)", ins);
        lyn_free(ins);
        applied++;
    }
    return applied;
}

bool lyn_migrator_rollback(LynDb *db, const LynMigration *migs, size_t count) {
    if (!lyn_migrator_init(db)) return false;
    LynVal *row = lyn_db_query_one(db, "SELECT MAX(batch) AS b FROM _lyn_migrations", NULL);
    int64_t batch = row ? lyn_obj_get_int(row, "b", 0) : 0;
    lyn_free(row);
    if (batch <= 0) return true;
    LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_int(batch));
    LynVal *rows = lyn_db_query(db, "SELECT id FROM _lyn_migrations WHERE batch = ? ORDER BY id DESC", p);
    lyn_free(p);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        const char *mid = lyn_obj_get_str(lyn_arr_get(rows, i), "id", "");
        for (size_t j = 0; j < count; j++) {
            if (strcmp(migs[j].id, mid) == 0 && migs[j].down_sql) {
                if (!lyn_db_exec_script(db, migs[j].down_sql)) { lyn_free(rows); return false; }
                break;
            }
        }
        LynVal *dp = lyn_arr(); lyn_arr_push(dp, lyn_str(mid));
        lyn_db_exec(db, "DELETE FROM _lyn_migrations WHERE id = ?", dp);
        lyn_free(dp);
    }
    lyn_free(rows);
    return true;
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Every .sql file and every one in the language of the app, of dir, in the order of their names */
static char **migration_files(const char *dir, size_t *n_out) {
    char **names = NULL;
    size_t n = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
        size_t l = strlen(e->d_name);
        if (e->d_name[0] == '.' || l < 5 || (strcmp(e->d_name + l - 4, ".sql") != 0 && !lyn_source_end(e->d_name))) continue;
        names = (char **)realloc(names, (n + 1) * sizeof(*names));
        names[n++] = lyn_strdup(e->d_name);
    }
    if (d) closedir(d);
    if (n) qsort(names, n, sizeof(*names), by_name);
    *n_out = n;
    return names;
}

LynVal *lyn_migrate_dir(LynDb *db, const char *dir, bool back) {
    if (!db || !lyn_migrator_init(db)) return NULL;
    size_t n = 0;
    char **names = migration_files(dir, &n);
    LynVal *done = lyn_arr(), *row = lyn_db_query_one(db, "SELECT COALESCE(MAX(batch), 0) AS b FROM _lyn_migrations", NULL);
    int64_t batch = lyn_obj_get_int(row, "b", 0) + (back ? 0 : 1);
    lyn_free(row);
    char why[sizeof(db->last_err)] = "";
    bool ok = lyn_db_begin(db);
    for (size_t k = 0; ok && k < n; k++) {
        const char *name = names[back ? n - 1 - k : k];
        LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_str(name));
        row = lyn_db_query_one(db, "SELECT batch FROM _lyn_migrations WHERE id = ?", p);
        lyn_free(p);
        bool todo = back ? row && batch > 0 && lyn_obj_get_int(row, "batch", 0) == batch : !row;
        lyn_free(row);
        if (!todo) continue;
        if (lyn_source_end(name)) { /* compiled into the app */
            ok = lyn_migration_run(db, name, back, why, sizeof(why));
            if (!ok) break;
            goto ran;
        }
        char *path = (char *)malloc(strlen(dir) + strlen(name) + 2);
        sprintf(path, "%s/%s", dir, name);
        char *sql = lyn_read_file_alloc(path, NULL), *down = NULL;
        free(path);
        for (char *l = sql; l && !down; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
            if (lyn_strncasecmp(l, "-- down", 7) == 0 && (!l[7] || isspace((unsigned char)l[7]))) down = l;
        if (!sql) { snprintf(why, sizeof(why), "%s can't be read", name); ok = false; }
        else if (back && !down) { snprintf(why, sizeof(why), "%s has no part \"-- down\"", name); ok = false; }
        else {
            if (!back && down) *down = '\0';
            char *own = lyn_remote_ids(lyn_db_kind(db), back ? down : sql);
            ok = lyn_db_exec_script(db, own);
            free(own);
            if (!ok) snprintf(why, sizeof(why), "%s: %.400s", name, db->last_err);
        }
        free(sql);
        if (!ok) break;
    ran:
        p = lyn_arr(); lyn_arr_push(p, lyn_str(name));
        if (!back) { lyn_arr_push(p, lyn_int(batch)); lyn_arr_push(p, utc_now()); }
        ok = lyn_db_exec(db, back ? "DELETE FROM _lyn_migrations WHERE id = ?"
                                  : "INSERT INTO _lyn_migrations (id, batch, applied_at) VALUES (?, ?, ?)", p) >= 0;
        lyn_free(p);
        lyn_arr_push(done, lyn_str(name));
    }
    if (ok) ok = lyn_db_commit(db);
    if (!ok) {
        if (!why[0]) snprintf(why, sizeof(why), "%.500s", db->last_err);
        lyn_db_undo(db);
        snprintf(db->last_err, sizeof(db->last_err), "%s", why);
        lyn_free(done);
        done = NULL;
    }
    for (size_t k = 0; k < n; k++) free(names[k]);
    free(names);
    return done;
}

LynVal *lyn_migrate_dir_status(LynDb *db, const char *dir) {
    LynVal *out = lyn_arr(), *kept = db && lyn_db_has_table(db, "_lyn_migrations") ? lyn_null() : NULL;
    size_t n = 0; /* (only looking makes no table) */
    char **names = migration_files(dir, &n);
    for (size_t k = 0; k < n; k++) {
        LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_str(names[k]));
        LynVal *row = kept ? lyn_db_query_one(db, "SELECT batch, applied_at FROM _lyn_migrations WHERE id = ?", p) : NULL;
        lyn_free(p);
        LynVal *m = lyn_obj();
        lyn_obj_set_str(m, "migration", names[k]);
        lyn_obj_set_str(m, "status", row ? "ran" : "pending");
        lyn_obj_set(m, "batch", row ? lyn_int(lyn_obj_get_int(row, "batch", 0)) : lyn_null());
        lyn_obj_set(m, "ran_at", row ? lyn_str(lyn_obj_get_str(row, "applied_at", "")) : lyn_null());
        lyn_arr_push(out, m);
        lyn_free(row);
        free(names[k]);
    }
    free(names);
    lyn_free(kept);
    return out;
}

LynVal *lyn_migrator_status(LynDb *db, const LynMigration *migs, size_t count) {
    lyn_migrator_init(db);
    LynVal *out = lyn_arr();
    for (size_t i = 0; i < count; i++) {
        LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_str(migs[i].id));
        LynVal *ex = lyn_db_query_one(db, "SELECT batch, applied_at FROM _lyn_migrations WHERE id = ?", p);
        lyn_free(p);
        LynVal *item = lyn_obj();
        lyn_obj_set_str(item, "id", migs[i].id);
        lyn_obj_set_bool(item, "applied", ex != NULL);
        if (ex) {
            lyn_obj_set_int(item, "batch", lyn_obj_get_int(ex, "batch", 0));
            lyn_obj_set_str(item, "applied_at", lyn_obj_get_str(ex, "applied_at", ""));
        }
        lyn_free(ex);
        lyn_arr_push(out, item);
    }
    return out;
}

/* ---------------- ActiveRecord Model (H-27 Fail-Closed guarded=["*"]) ---------------- */

static bool list_contains(const char **list, const char *item) {
    if (!list) return false;
    for (size_t i = 0; list[i]; i++) {
        if (strcmp(list[i], item) == 0) return true;
    }
    return false;
}

LynVal *lyn_model_filter_attrs(const LynModelSchema *schema, const LynVal *attrs) {
    LynVal *filtered = lyn_obj();
    if (!schema || !attrs || attrs->type != LYN_OBJ) return filtered;
    /* H-27: Fail closed when fillable is empty/NULL and guarded is not explicitly empty */
    bool guarded_all = (!schema->guarded) || list_contains(schema->guarded, "*");
    for (size_t i = 0; i < attrs->u.o.len; i++) {
        const char *k = attrs->u.o.entries[i].key;
        bool valid_ident = k[0] != '\0';
        for (const char *p = k; *p; p++) if (!is_ident_char(*p)) { valid_ident = false; break; }
        if (!valid_ident) continue;
        if (schema->fillable) {
            if (!list_contains(schema->fillable, k)) continue;
        } else if (guarded_all || list_contains(schema->guarded, k)) {
            continue;
        }
        lyn_obj_set(filtered, k, lyn_clone(attrs->u.o.entries[i].val));
    }
    return filtered;
}

int64_t lyn_model_create(LynDb *db, const LynModelSchema *schema, const LynVal *attrs) {
    LynVal *f = lyn_model_filter_attrs(schema, attrs);
    if (f->u.o.len == 0) { lyn_free(f); return -1; }
    LynBuf sql, vals;
    lynbuf_init(&sql); lynbuf_init(&vals);
    LynVal *params = lyn_arr();
    lynbuf_appendf(&sql, "INSERT INTO %s (", schema->table);
    for (size_t i = 0; i < f->u.o.len; i++) {
        if (i > 0) { lynbuf_puts(&sql, ", "); lynbuf_puts(&vals, ", "); }
        char *name = lyn_db_quote(db, f->u.o.entries[i].key); /* a column may be called "order" */
        lynbuf_puts(&sql, name);
        free(name);
        lynbuf_putc(&vals, '?');
        lyn_arr_push(params, lyn_clone(f->u.o.entries[i].val));
    }
    lynbuf_appendf(&sql, ") VALUES (%s)", vals.data);
    int64_t id = lyn_db_insert(db, sql.data, params, schema->pk);
    lynbuf_free(&sql); lynbuf_free(&vals); lyn_free(params); lyn_free(f);
    return id;
}

bool lyn_model_update(LynDb *db, const LynModelSchema *schema, int64_t id, const LynVal *attrs) {
    LynVal *f = lyn_model_filter_attrs(schema, attrs);
    if (f->u.o.len == 0) { lyn_free(f); return false; }
    LynBuf sql;
    lynbuf_init(&sql);
    LynVal *params = lyn_arr();
    lynbuf_appendf(&sql, "UPDATE %s SET ", schema->table);
    for (size_t i = 0; i < f->u.o.len; i++) {
        if (i > 0) lynbuf_puts(&sql, ", ");
        char *name = lyn_db_quote(db, f->u.o.entries[i].key);
        lynbuf_appendf(&sql, "%s = ?", name);
        free(name);
        lyn_arr_push(params, lyn_clone(f->u.o.entries[i].val));
    }
    lynbuf_appendf(&sql, " WHERE %s = ?", schema->pk ? schema->pk : "id");
    lyn_arr_push(params, lyn_int(id));
    int64_t rc = lyn_db_exec(db, sql.data, params);
    lynbuf_free(&sql); lyn_free(params); lyn_free(f);
    return rc >= 0;
}

LynVal *lyn_model_find(LynDb *db, const LynModelSchema *schema, int64_t id) {
    LynBuf sql;
    lynbuf_init(&sql);
    lynbuf_appendf(&sql, "SELECT * FROM %s WHERE %s = ?", schema->table, schema->pk ? schema->pk : "id");
    LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_int(id));
    LynVal *row = lyn_db_query_one(db, sql.data, p);
    lynbuf_free(&sql); lyn_free(p);
    return row;
}

LynVal *lyn_model_all(LynDb *db, const LynModelSchema *schema) {
    LynBuf sql;
    lynbuf_init(&sql);
    lynbuf_appendf(&sql, "SELECT * FROM %s", schema->table);
    LynVal *rows = lyn_db_query(db, sql.data, NULL);
    lynbuf_free(&sql);
    return rows;
}

bool lyn_model_delete(LynDb *db, const LynModelSchema *schema, int64_t id) {
    LynBuf sql;
    lynbuf_init(&sql);
    lynbuf_appendf(&sql, "DELETE FROM %s WHERE %s = ?", schema->table, schema->pk ? schema->pk : "id");
    LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_int(id));
    int64_t rc = lyn_db_exec(db, sql.data, p);
    lynbuf_free(&sql); lyn_free(p);
    return rc > 0;
}

/* ---------------- Studio's SQL Runner ---------------- */

/* What comes after blanks and comments */
static const char *skip_blank(const char *p) {
    for (;;) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (p[0] == '-' && p[1] == '-') { while (*p && *p != '\n') p++; continue; }
        if (p[0] == '/' && p[1] == '*') { const char *e = strstr(p + 2, "*/"); p = e ? e + 2 : p + strlen(p); continue; }
        return p;
    }
}

/* The first word of a statement, after blanks and comments, in capitals */
static const char *first_word(const char *sql, char *out, size_t cap) {
    const char *p = skip_blank(sql);
    size_t n = 0;
    while (isalpha((unsigned char)p[n]) && n + 1 < cap) { out[n] = (char)toupper((unsigned char)p[n]); n++; }
    out[n] = '\0';
    return p + n;
}

/* A statement that must not change anything: one statement, a SELECT (WITH, VALUES, EXPLAIN, or a PRAGMA that
 * only reads), and sqlite3_stmt_readonly says so before it runs. ATTACH and BEGIN count as read-only for SQLite
 * (they change no table), but ATTACH can make a file: only the statements above are let through. NULL with why;
 * *refused tells "not read-only" (run it with Allow write) from a mistake in the SQL. */
/* May this PRAGMA (p: what stands after the word) run as a read? Only those that show something; name(value) sets a
 * value, except for the ones that are about one table. NULL: yes. */
static const char *pragma_problem(const char *p, char *buf, size_t cap) {
    static const char *const SHOW[] = {"database_list", "collation_list", "compile_options", "function_list", "module_list", "pragma_list",
                                       "table_list", "user_version", "application_id", "encoding", "page_count", "page_size", "freelist_count",
                                       "schema_version", "data_version", "foreign_keys", "journal_mode", "integrity_check", "quick_check", NULL};
    static const char *const TABLE[] = {"table_info", "table_xinfo", "table_list", "index_list", "index_info", "index_xinfo", "foreign_key_list",
                                        "foreign_key_check", "integrity_check", "quick_check", NULL};
    while (isspace((unsigned char)*p)) p++;
    const char *dot = p;
    while (isalnum((unsigned char)*dot) || *dot == '_') dot++;
    if (*dot == '.') p = dot + 1; /* main.table_info */
    char name[48];
    size_t n = 0;
    while ((isalnum((unsigned char)p[n]) || p[n] == '_') && n + 1 < sizeof(name)) { name[n] = (char)tolower((unsigned char)p[n]); n++; }
    name[n] = '\0';
    const char *rest = p + n;
    while (isspace((unsigned char)*rest) || *rest == ';') rest++;
    bool shows = false, of_table = false;
    for (int i = 0; SHOW[i]; i++) shows = shows || strcmp(SHOW[i], name) == 0;
    for (int i = 0; TABLE[i]; i++) of_table = of_table || strcmp(TABLE[i], name) == 0;
    if (!shows && !of_table) { snprintf(buf, cap, "PRAGMA %s is not one of those that only read", name); return buf; }
    if (*rest && !(*rest == '(' && of_table)) { snprintf(buf, cap, "PRAGMA %s would set a value", name); return buf; }
    return NULL;
}

/* For a server: inside of a transaction that only reads, which the server itself watches over */
static LynVal *remote_readonly(LynDb *db, const char *sql, const char *kw, size_t keep, int64_t *count, char *why, size_t cap, bool *refused) {
    LynDbKind kind = lyn_db_kind(db);
    LynRemote *r = db->remote;
    LynVal *rows = NULL;
    if (lyn_sql_is_more(kind, sql)) { *refused = true; snprintf(why, cap, "it is more than one statement"); return NULL; }
    for (const char *p = sql; kind == LYN_MYSQL && *p; p++) if (lyn_strncasecmp(p, "OUTFILE", 7) == 0 || lyn_strncasecmp(p, "DUMPFILE", 8) == 0) { *refused = true; snprintf(why, cap, "it writes a file"); return NULL; }
    pthread_mutex_lock(&db->mu);
    LynDone d;
    if (lyn_remote_in_transaction(r)) { snprintf(why, cap, "a transaction is open"); goto out; }
    const char *limit = kind == LYN_PGSQL ? "SET LOCAL statement_timeout = 10000" : r->maria ? "SET SESSION max_statement_time = 10" : "SET SESSION max_execution_time = 10000";
    if (kind == LYN_MYSQL && !lyn_remote_run(r, limit, NULL, false, &d)) goto failed;
    if (!lyn_remote_run(r, kind == LYN_PGSQL ? "BEGIN READ ONLY" : "START TRANSACTION READ ONLY", NULL, false, &d)) goto failed;
    if (kind == LYN_PGSQL && !lyn_remote_run(r, limit, NULL, false, &d)) goto failed;
    if (!lyn_remote_run(r, sql, NULL, true, &d)) {
        lyn_free(d.rows);
        *refused = strstr(r->why, "(25006)") != NULL || strstr(r->why, "(1792)") != NULL;
        if (*refused) snprintf(why, cap, "it isn't read-only");
        else if (strstr(r->why, "(57014)") || strstr(r->why, "(3024)") || strstr(r->why, "(1969)")) snprintf(why, cap, "Stopped: it took more than 10 seconds");
        else snprintf(why, cap, "%s", r->why);
    } else {
        rows = d.rows;
        *count = (int64_t)lyn_arr_len(rows);
        for (size_t i = keep; i < rows->u.a.len; i++) lyn_free(rows->u.a.items[i]);
        if (rows->u.a.len > keep) rows->u.a.len = keep;
    }
    (void)kw;
    lyn_remote_end(r);
    if (kind == LYN_MYSQL) lyn_remote_run(r, r->maria ? "SET SESSION max_statement_time = 0" : "SET SESSION max_execution_time = 0", NULL, false, &d);
    goto out;
failed:
    snprintf(why, cap, "%s", r->why);
    lyn_remote_end(r);
out:
    pthread_mutex_unlock(&db->mu);
    return rows;
}

static int too_late(void *until) { return time(NULL) > *(time_t *)until; }

LynVal *lyn_db_query_readonly(LynDb *db, const char *sql, size_t keep, int64_t *count, char *why, size_t cap, bool *refused) {
    *refused = false;
    *count = 0;
    if (!usable(db, sql)) { snprintf(why, cap, "no database"); return NULL; }
    char kw[16];
    const char *after = first_word(sql, kw, sizeof(kw));
    bool reading = strcmp(kw, "SELECT") == 0 || strcmp(kw, "WITH") == 0 || strcmp(kw, "VALUES") == 0 || strcmp(kw, "EXPLAIN") == 0;
    if (db->remote) reading = reading || strcmp(kw, "SHOW") == 0 || strcmp(kw, "TABLE") == 0 || strcmp(kw, "DESCRIBE") == 0;
    else if (strcmp(kw, "PRAGMA") == 0) { if (pragma_problem(after, why, cap)) { *refused = true; return NULL; } reading = true; }
    if (!reading) { *refused = true; snprintf(why, cap, *kw ? "%s isn't a query that only reads" : "it is empty", kw); return NULL; }
    if (db->remote) return remote_readonly(db, sql, kw, keep, count, why, cap, refused);
    pthread_mutex_lock(&db->mu);
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    sqlite3_stmt *stmt = NULL;
    const char *tail = NULL;
    LynVal *rows = NULL;
    if (sqlite3_prepare_v2(h, sql, -1, &stmt, &tail) != SQLITE_OK) { snprintf(why, cap, "%s", problem(db, sqlite3_errmsg(h))); goto out; }
    while (tail && (tail = skip_blank(tail)) && *tail == ';') tail++; /* (a comment after the ; is no statement) */
    if (tail && *tail) { *refused = true; snprintf(why, cap, "it is more than one statement"); goto out; }
    if (!stmt) { *refused = true; snprintf(why, cap, "it is empty"); goto out; }
    if (!sqlite3_stmt_readonly(stmt)) { *refused = true; snprintf(why, cap, "it isn't read-only"); goto out; }
    rows = lyn_arr();
    int ncols = sqlite3_column_count(stmt), step;
    time_t until = time(NULL) + 10; /* the app waits for it: a query without an end doesn't stop it for good */
    sqlite3_progress_handler(h, 100000, too_late, &until);
    sqlite3_exec(h, "PRAGMA query_only = ON", NULL, NULL, NULL); /* whatever it is, it changes nothing */
    while ((step = sqlite3_step(stmt)) == SQLITE_ROW) {
        if ((size_t)(*count)++ >= keep) continue;
        LynVal *row = lyn_obj();
        for (int c = 0; c < ncols; c++) {
            const char *name = sqlite3_column_name(stmt, c);
            int ct = sqlite3_column_type(stmt, c);
            if (ct == SQLITE_NULL) lyn_obj_set(row, name, lyn_null());
            else if (ct == SQLITE_INTEGER) lyn_obj_set_int(row, name, sqlite3_column_int64(stmt, c));
            else if (ct == SQLITE_FLOAT) lyn_obj_set_double(row, name, sqlite3_column_double(stmt, c));
            else {
                const char *txt = (const char *)sqlite3_column_text(stmt, c);
                lyn_obj_set(row, name, lyn_strn(txt ? txt : "", (size_t)sqlite3_column_bytes(stmt, c)));
            }
        }
        lyn_arr_push(rows, row);
    }
    if (step != SQLITE_DONE) {
        snprintf(why, cap, "%s", step == SQLITE_INTERRUPT ? "Stopped: it took more than 10 seconds" : sqlite3_errmsg(h));
        lyn_free(rows);
        rows = NULL;
    }
    sqlite3_progress_handler(h, 0, NULL, NULL);
    sqlite3_reset(stmt);
    sqlite3_exec(h, "PRAGMA query_only = OFF", NULL, NULL, NULL);
out:
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->mu);
    return rows;
}

/* Any SQL, one statement or more (Studio's SQL Runner with "Allow write queries"); the rows it changed. A transaction that
   it leaves open is rolled back at once: false, with *left_open */
bool lyn_db_run_sql(LynDb *db, const char *sql, int64_t *affected, bool *left_open, char *why, size_t cap) {
    *affected = 0;
    *left_open = false;
    if (!usable(db, sql)) { snprintf(why, cap, "no database"); return false; }
    pthread_mutex_lock(&db->mu);
    if (db->remote) {
        LynRemote *r = db->remote;
        bool was = lyn_remote_in_transaction(r), did = lyn_remote_script(r, sql, affected);
        lyn_cached_note(db, NULL);
        if (!did) snprintf(why, cap, "%s", r->why);
        if (!was && lyn_remote_end(r) && did) {
            snprintf(why, cap, "This began a transaction and didn't end it, so what it did since then was rolled back");
            *left_open = true;
            did = false;
        }
        pthread_mutex_unlock(&db->mu);
        return did;
    }
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    int64_t before = sqlite3_total_changes64(h);
    bool was_open = !sqlite3_get_autocommit(h); /* the app's, which ends it itself */
    char *msg = NULL;
    lyn_ready_note(db, sql);
    time_t until = time(NULL) + 10; /* as for one that only reads */
    sqlite3_progress_handler(h, 100000, too_late, &until);
    int rc = sqlite3_exec(h, sql, NULL, NULL, &msg);
    lyn_cached_note(db, NULL);
    sqlite3_progress_handler(h, 0, NULL, NULL);
    bool ok = rc == SQLITE_OK;
    if (rc == SQLITE_INTERRUPT) snprintf(why, cap, "Stopped: it took more than 10 seconds. Nothing of the statement that ran then is kept");
    else if (!ok) snprintf(why, cap, "%s", problem(db, msg ? msg : sqlite3_errmsg(h)));
    sqlite3_free(msg);
    *affected = sqlite3_total_changes64(h) - before;
    if (!was_open && !sqlite3_get_autocommit(h)) {
        sqlite3_exec(h, "ROLLBACK", NULL, NULL, NULL);
        if (ok) snprintf(why, cap, "This began a transaction and didn't end it, so what it did since then was rolled back");
        *left_open = ok;
        ok = false;
    }
    pthread_mutex_unlock(&db->mu);
    return ok;
}
