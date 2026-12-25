/* The schema builder: columns are kept as they are named, and become the SQL of the database at hand in lyn_schema_sql */
#define _POSIX_C_SOURCE 200809L
#include "lyn_schema.h"
#include "lyn_names.h"
#include "lyn_eval.h"
#include "lyn_runtime.h"
#include "lyn_tx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef t_default

enum { MOST_NAME = 63 }; /* PostgreSQL cuts a longer one without a word */

struct LynTable {
    LynDb    *db;
    char     *name;      /* as given */
    bool      create, if_not_exists;
    LynVal   *cols;      /* [{name, type, a, b, nullable, unique, default, now}] */
    LynVal   *indexes;   /* [{columns, unique}] */
    LynVal   *foreign;   /* [{column, table, id, on}] */
    LynVal   *drops;     /* [{index: columns} | {column} | {from, to}] in their order */
    LynQuery *check;     /* keeps the first mistake */
};

LynTable *lyn_schema(LynDb *db, const char *table, bool create) {
    LynTable *t = (LynTable *)calloc(1, sizeof(LynTable));
    lyn_pstr((char *)t);
    t->db = db;
    t->name = lyn_pstr(lyn_strdup(table ? table : ""));
    t->create = create;
    t->cols = lyn_p(lyn_arr());
    t->indexes = lyn_p(lyn_arr());
    t->foreign = lyn_p(lyn_arr());
    t->drops = lyn_p(lyn_arr());
    t->check = lyn_query(db, table);
    return t;
}

static LynDb *here(void) { LynReqCtx *rc = lyn_cur_rc(); return rc && rc->app ? rc->app->db : NULL; }
LynTable *schema_create(const char *table) { return lyn_schema(here(), table, true); }
LynTable *schema_table(const char *table) { return lyn_schema(here(), table, false); }

/* ---------------- Columns ---------------- */

static LynVal *add(LynTable *t, const char *name, const char *type, int a, int b) {
    LynVal *c = lyn_obj();
    lyn_obj_set_str(c, "name", name ? name : "");
    lyn_obj_set_str(c, "type", type);
    lyn_obj_set_int(c, "a", a);
    lyn_obj_set_int(c, "b", b);
    char *n = t->db ? lyn_db_ident(t->db, name) : NULL;
    if (t->db && (!n || strchr(name, '.'))) lyn_q_fail(t->check, "\"%.80s\" can't be the name of a column", name ? name : "");
    free(n);
    for (size_t i = 0; i < lyn_arr_len(t->cols); i++) if (name && strcmp(lyn_obj_get_str(lyn_arr_get(t->cols, i), "name", ""), name) == 0) lyn_q_fail(t->check, "there are two columns \"%.80s\"", name);
    lyn_arr_push(t->cols, c);
    return c;
}

void t_id(LynTable *t) { add(t, "id", "id", 0, 0); }
void t_string(LynTable *t, const char *name, int most) {
    if (most < 0 || most > 16383) lyn_q_fail(t->check, LYN_SAY_T_STRING ": 1 to 16383 characters; " LYN_SAY_T_TEXT " has no limit", name ? name : "", most);
    add(t, name, "string", most ? most : 255, 0);
}
void t_text(LynTable *t, const char *name) { add(t, name, "text", 0, 0); }
void t_integer(LynTable *t, const char *name) { add(t, name, "integer", 0, 0); }
void t_big_integer(LynTable *t, const char *name) { add(t, name, "big", 0, 0); }
void t_float(LynTable *t, const char *name) { add(t, name, "float", 0, 0); }
void t_decimal(LynTable *t, const char *name, int digits, int after) {
    if (digits < 1 || digits > 38 || after < 0 || after > digits) lyn_q_fail(t->check, LYN_SAY_T_DECIMAL ": 1 to 38 digits, and no more after the point than in all", name ? name : "", digits, after);
    add(t, name, "decimal", digits, after);
}
void t_boolean(LynTable *t, const char *name) { add(t, name, "boolean", 0, 0); }
void t_date(LynTable *t, const char *name) { add(t, name, "date", 0, 0); }
void t_timestamp(LynTable *t, const char *name) { add(t, name, "timestamp", 0, 0); }
void t_json(LynTable *t, const char *name) { add(t, name, "json", 0, 0); }
void t_timestamps(LynTable *t) {
    lyn_obj_set_bool(add(t, "created_at", "timestamp", 0, 0), "now", true);
    if (!t->create) { LynVal *c = lyn_arr_get(t->cols, lyn_arr_len(t->cols) - 1); lyn_obj_del(c, "now"); lyn_obj_set_bool(c, "nullable", true); } /* SQLite adds no column whose default is a time */
    lyn_obj_set_bool(add(t, "updated_at", "timestamp", 0, 0), "nullable", true);
}
void t_soft_deletes(LynTable *t) { lyn_obj_set_bool(add(t, "deleted_at", "timestamp", 0, 0), "nullable", true); }

static LynVal *last(LynTable *t, const char *what) {
    LynVal *c = lyn_arr_get(t->cols, lyn_arr_len(t->cols) - 1);
    if (!lyn_arr_len(t->cols)) { lyn_q_fail(t->check, "%s stands behind a column", what); return NULL; }
    return c;
}
void t_nullable(LynTable *t) { LynVal *c = last(t, LYN_SAY_T_NULLABLE); if (c) lyn_obj_set_bool(c, "nullable", true); }
void t_unique(LynTable *t) { LynVal *c = last(t, LYN_SAY_T_UNIQUE); if (c) lyn_obj_set_bool(c, "unique", true); }
void t_default(LynTable *t, const LynVal *value) {
    LynVal *c = last(t, LYN_SAY_T_DEFAULT);
    if (value && (value->type == LYN_ARR || value->type == LYN_OBJ)) lyn_q_fail(t->check, LYN_SAY_T_DEFAULT " takes one value; for " LYN_SAY_T_JSON " give text");
    if (c) lyn_obj_set(c, "default", value ? lyn_clone(value) : lyn_null());
}
void t_default_now(LynTable *t) { LynVal *c = last(t, LYN_SAY_T_DEFAULT_NOW); if (c) lyn_obj_set_bool(c, "now", true); }

static void index_of(LynTable *t, const char *columns, bool unique) {
    LynVal *i = lyn_obj();
    lyn_obj_set_str(i, "columns", columns ? columns : "");
    lyn_obj_set_bool(i, "unique", unique);
    lyn_arr_push(t->indexes, i);
}
void t_index(LynTable *t, const char *columns) { index_of(t, columns, false); }
void t_unique_index(LynTable *t, const char *columns) { index_of(t, columns, true); }

void t_foreign(LynTable *t, const char *column, const char *table, const char *id, const char *on_delete) {
    static const char *const DOES[][2] = {{"cascade", "CASCADE"}, {"set null", "SET NULL"}, {"restrict", "RESTRICT"}, {"no action", "NO ACTION"}, {NULL, NULL}};
    const char *is = NULL;
    for (int i = 0; DOES[i][0]; i++) if (!on_delete ? i == 3 : lyn_strcasecmp(DOES[i][0], on_delete) == 0) is = DOES[i][1];
    if (!is) lyn_q_fail(t->check, LYN_SAY_T_FOREIGN ": \"%.40s\" isn't one of cascade, set null, restrict", on_delete);
    LynVal *f = lyn_obj();
    lyn_obj_set_str(f, "column", column ? column : "");
    lyn_obj_set_str(f, "table", table ? table : "");
    lyn_obj_set_str(f, "id", id && *id ? id : "id");
    lyn_obj_set_str(f, "on", is ? is : "");
    lyn_arr_push(t->foreign, f);
}

static void later(LynTable *t, const char *a, const char *x, const char *b, const char *y) {
    if (t->create) { lyn_q_fail(t->check, "a new table has nothing to drop or rename: begin with " LYN_SAY_SCHEMA_TABLE); return; }
    LynVal *d = lyn_obj();
    lyn_obj_set_str(d, a, x ? x : "");
    if (b) lyn_obj_set_str(d, b, y ? y : "");
    lyn_arr_push(t->drops, d);
}
void t_drop_column(LynTable *t, const char *name) { later(t, "column", name, NULL, NULL); }
void t_rename_column(LynTable *t, const char *from, const char *to) { later(t, "from", from, "to", to); }
void t_drop_index(LynTable *t, const char *columns) { later(t, "index", columns, NULL, NULL); }
void t_if_not_exists(LynTable *t) { t->if_not_exists = true; }

/* ---------------- SQL ---------------- */

static const char *type_of(const LynTable *t, const LynVal *c, char room[40]) {
    LynDbKind k = lyn_db_kind(t->db);
    const char *is = lyn_obj_get_str(c, "type", "");
    int a = (int)lyn_obj_get_int(c, "a", 0), b = (int)lyn_obj_get_int(c, "b", 0);
    if (strcmp(is, "string") == 0) { if (k == LYN_SQLITE) return "TEXT"; snprintf(room, 40, "VARCHAR(%d)", a); return room; }
    if (strcmp(is, "decimal") == 0) { snprintf(room, 40, "%s(%d, %d)", k == LYN_PGSQL ? "NUMERIC" : "DECIMAL", a, b); return room; }
    if (strcmp(is, "text") == 0) return "TEXT";
    if (strcmp(is, "integer") == 0) return "INTEGER";
    if (strcmp(is, "big") == 0) return k == LYN_SQLITE ? "INTEGER" : "BIGINT";
    if (strcmp(is, "float") == 0) return k == LYN_SQLITE ? "REAL" : k == LYN_PGSQL ? "DOUBLE PRECISION" : "DOUBLE";
    if (strcmp(is, "boolean") == 0) return k == LYN_PGSQL ? "BOOLEAN" : k == LYN_MYSQL ? "TINYINT(1)" : "INTEGER";
    if (strcmp(is, "date") == 0) return k == LYN_SQLITE ? "TEXT" : "DATE";
    if (strcmp(is, "timestamp") == 0) return k == LYN_SQLITE ? "TEXT" : k == LYN_MYSQL ? "DATETIME" : "TIMESTAMP";
    return k == LYN_PGSQL ? "JSONB" : k == LYN_MYSQL ? "JSON" : "TEXT";
}

static void put_text(LynBuf *b, const char *s, bool my) {
    lynbuf_putc(b, '\'');
    for (; *s; s++) { if (*s == '\'' || (my && *s == '\\')) lynbuf_putc(b, *s); lynbuf_putc(b, *s); }
    lynbuf_putc(b, '\'');
}

static void column_sql(LynTable *t, const LynVal *c, LynBuf *b) {
    LynDbKind k = lyn_db_kind(t->db);
    char room[40], *n = lyn_db_ident(t->db, lyn_obj_get_str(c, "name", ""));
    const char *is = lyn_obj_get_str(c, "type", "");
    lynbuf_puts(b, n ? n : "");
    free(n);
    if (strcmp(is, "id") == 0) { lynbuf_puts(b, k == LYN_SQLITE ? " INTEGER PRIMARY KEY AUTOINCREMENT" : k == LYN_PGSQL ? " BIGSERIAL PRIMARY KEY" : " BIGINT AUTO_INCREMENT PRIMARY KEY"); return; }
    lynbuf_appendf(b, " %s%s", type_of(t, c, room), lyn_obj_get_bool(c, "nullable", false) ? "" : " NOT NULL");
    if (t->create && lyn_obj_get_bool(c, "unique", false)) lynbuf_puts(b, " UNIQUE");
    const LynVal *d = lyn_obj_get(c, "default");
    if (lyn_obj_get_bool(c, "now", false)) lynbuf_puts(b, " DEFAULT CURRENT_TIMESTAMP");
    else if (d) {
        lynbuf_puts(b, " DEFAULT ");
        if (d->type == LYN_NULL) lynbuf_puts(b, "NULL");
        else if (strcmp(is, "boolean") == 0) { bool yes = lyn_is_truthy(d) && !(d->type == LYN_STR && strcmp(lyn_as_str(d, ""), "0") == 0); lynbuf_puts(b, k == LYN_PGSQL ? (yes ? "TRUE" : "FALSE") : yes ? "1" : "0"); }
        else if (d->type == LYN_STR && k == LYN_MYSQL && (strcmp(is, "text") == 0 || strcmp(is, "json") == 0)) { lynbuf_putc(b, '('); put_text(b, lyn_as_str(d, ""), true); lynbuf_putc(b, ')'); }
        else if (d->type == LYN_STR) put_text(b, lyn_as_str(d, ""), k == LYN_MYSQL);
        else { char *s = d->type == LYN_BOOL ? lyn_strdup(d->u.b ? "1" : "0") : lyn_to_cstr_alloc(d); lynbuf_puts(b, s); free(s); }
    }
}

/* teas_name_idx; what is too long for a name ends in a number made of all of it */
static char *index_name(LynTable *t, const char *columns, bool unique) {
    LynBuf b;
    lynbuf_init(&b);
    const char *dot = strrchr(t->name, '.');
    lynbuf_puts(&b, dot ? dot + 1 : t->name);
    for (const char *p = columns; *p; p++) if (*p != ' ') { if (p == columns || p[-1] == ',' || (p[-1] == ' ' && (p < columns + 2 || p[-2] == ','))) lynbuf_putc(&b, '_'); if (*p != ',') lynbuf_putc(&b, *p); }
    lynbuf_puts(&b, unique ? "_uniq" : "_idx");
    if (b.len > MOST_NAME) {
        uint32_t h = 2166136261u;
        for (size_t i = 0; i < b.len; i++) h = (h ^ (unsigned char)b.data[i]) * 16777619u;
        size_t keep = lyn_utf8_bytes(b.data, MOST_NAME - 9, MOST_NAME);
        b.len = keep;
        b.data[keep] = '\0';
        lynbuf_appendf(&b, "_%08x", h);
    }
    char *q = lyn_db_ident(t->db, b.data);
    lynbuf_free(&b);
    return q ? q : lyn_strdup("");
}

static char *names(LynTable *t, const char *columns) {
    LynBuf b;
    lynbuf_init(&b);
    for (const char *p = columns;;) {
        size_t n = strcspn(p, ",");
        char *raw = lyn_strndup(p, n), *one = lyn_trim_alloc(raw), *q = lyn_db_ident(t->db, one);
        if (!q) lyn_q_fail(t->check, "\"%.80s\" can't be the name of a column", one);
        lynbuf_appendf(&b, "%s%s", b.len ? ", " : "", q ? q : "");
        free(raw); free(one); free(q);
        if (!p[n]) return lynbuf_steal(&b);
        p += n + 1;
    }
}

static void say(LynVal *out, LynBuf *b) { lyn_arr_push(out, lyn_str(b->data ? b->data : "")); lynbuf_free(b); lynbuf_init(b); }

static void index_sql(LynTable *t, const char *columns, bool unique, LynVal *out) {
    LynBuf b;
    lynbuf_init(&b);
    char *n = index_name(t, columns, unique), *c = names(t, columns), *q = lyn_db_ident(t->db, t->name);
    lynbuf_appendf(&b, "CREATE %sINDEX %s ON %s (%s)", unique ? "UNIQUE " : "", n, q ? q : "", c);
    say(out, &b);
    free(n); free(c); free(q);
}

LynVal *lyn_schema_sql(LynTable *t) {
    LynVal *out = lyn_p(lyn_arr());
    if (!t->db || *q_error(t->check)) return out;
    LynBuf b;
    lynbuf_init(&b);
    char *table = lyn_db_ident(t->db, t->name);
    if (!table) table = lyn_strdup("");
    if (t->create) {
        if (!lyn_arr_len(t->cols)) lyn_q_fail(t->check, "the table \"%.80s\" has no columns", t->name);
        lynbuf_appendf(&b, "CREATE TABLE %s (", table);
        for (size_t i = 0; i < lyn_arr_len(t->cols); i++) { if (i) lynbuf_puts(&b, ", "); column_sql(t, lyn_arr_get(t->cols, i), &b); }
    }
    for (size_t i = 0; i < lyn_arr_len(t->foreign); i++) {
        const LynVal *f = lyn_arr_get(t->foreign, i);
        char *c = names(t, lyn_obj_get_str(f, "column", "")), *r = lyn_db_ident(t->db, lyn_obj_get_str(f, "table", "")), *id = names(t, lyn_obj_get_str(f, "id", "id"));
        if (!r) lyn_q_fail(t->check, LYN_SAY_T_FOREIGN ": \"%.80s\" can't be a table", lyn_obj_get_str(f, "table", ""));
        if (!t->create && lyn_db_kind(t->db) == LYN_SQLITE) lyn_q_fail(t->check, "SQLite adds no foreign key to a table that is there: make a new table and copy the rows");
        if (!t->create) lynbuf_appendf(&b, "ALTER TABLE %s ADD ", table); else lynbuf_puts(&b, ", ");
        lynbuf_appendf(&b, "FOREIGN KEY (%s) REFERENCES %s (%s) ON DELETE %s", c, r ? r : "", id, lyn_obj_get_str(f, "on", ""));
        if (!t->create) say(out, &b);
        free(c); free(r); free(id);
    }
    if (t->create) { lynbuf_puts(&b, ")"); say(out, &b); }
    for (size_t i = 0; i < lyn_arr_len(t->drops); i++) {
        const LynVal *d = lyn_arr_get(t->drops, i);
        const char *ix = lyn_obj_get_str(d, "index", NULL), *col = lyn_obj_get_str(d, "column", NULL);
        if (ix) for (int u = 0; u < 2; u++) { /* which of the two it was isn't known: the one that is there */
            char *n = index_name(t, ix, u);
            char *plain = lyn_strdup(n); /* without its quotes */
            size_t w = 0;
            for (char *p = plain; *p; p++) if (*p != '"' && *p != '`') plain[w++] = *p;
            plain[w] = '\0';
            if (lyn_db_has_index(t->db, t->name, plain)) { lynbuf_appendf(&b, lyn_db_kind(t->db) == LYN_MYSQL ? "DROP INDEX %s ON %s" : "DROP INDEX %s", n, table); say(out, &b); }
            free(plain); free(n);
        }
        else if (col) { char *c = names(t, col); lynbuf_appendf(&b, "ALTER TABLE %s DROP COLUMN %s", table, c); say(out, &b); free(c); }
        else {
            char *x = names(t, lyn_obj_get_str(d, "from", "")), *y = names(t, lyn_obj_get_str(d, "to", ""));
            lynbuf_appendf(&b, "ALTER TABLE %s RENAME COLUMN %s TO %s", table, x, y);
            say(out, &b);
            free(x); free(y);
        }
    }
    for (size_t i = 0; !t->create && i < lyn_arr_len(t->cols); i++) {
        const LynVal *c = lyn_arr_get(t->cols, i);
        lynbuf_appendf(&b, "ALTER TABLE %s ADD COLUMN ", table);
        column_sql(t, c, &b);
        say(out, &b);
        if (lyn_obj_get_bool(c, "unique", false)) index_sql(t, lyn_obj_get_str(c, "name", ""), true, out);
    }
    for (size_t i = 0; i < lyn_arr_len(t->indexes); i++) { const LynVal *x = lyn_arr_get(t->indexes, i); index_sql(t, lyn_obj_get_str(x, "columns", ""), lyn_obj_get_bool(x, "unique", false), out); }
    lynbuf_free(&b);
    free(table);
    return out;
}

/* ---------------- Doing it ---------------- */

static bool failed(LynDb *db, const char *table, const char *why) {
    char *text = lyn_fmt("table %s: %s", table, why);
    lyn_app_mistake(db, text);
    if (!lyn_cur_rc()) free(text);
    return false;
}

bool schema_save(LynTable *t) {
    if (!t) return false;
    if (!t->db) return failed(NULL, t->name, "there is no database here");
    if (t->create && t->if_not_exists && lyn_db_has_table(t->db, t->name)) return true;
    LynVal *all = lyn_schema_sql(t);
    if (*q_error(t->check)) return failed(t->db, t->name, q_error(t->check));
    bool own = lyn_arr_len(all) > 1 && lyn_db_level(t->db) == 0 && lyn_db_begin(t->db), ok = true;
    for (size_t i = 0; ok && i < lyn_arr_len(all); i++) ok = lyn_db_exec(t->db, lyn_as_str(lyn_arr_get(all, i), ""), NULL) >= 0;
    if (own && !(ok ? lyn_db_commit(t->db) : lyn_db_rollback(t->db))) ok = false;
    return ok;
}

static bool one(const char *fmt, const char *a, const char *b) {
    LynDb *db = here();
    char *x = db ? lyn_db_ident(db, a) : NULL, *y = db && b ? lyn_db_ident(db, b) : NULL;
    if (!db || !x || (b && !y)) { free(x); free(y); return failed(db, a ? a : "", db ? "this can't be a table's name" : "there is no database here"); }
    LynBuf s;
    lynbuf_init(&s);
    lynbuf_appendf(&s, fmt, x, y);
    bool ok = lyn_db_exec(db, s.data, NULL) >= 0;
    lynbuf_free(&s);
    free(x); free(y);
    return ok;
}

bool schema_drop(const char *table) { return !schema_has_table(table) || one("DROP TABLE %s", table, NULL); }
bool schema_rename(const char *from, const char *to) { return one("ALTER TABLE %s RENAME TO %s", from, to); }
bool schema_has_table(const char *table) { LynDb *db = here(); return db && table && lyn_db_has_table(db, table); }

bool schema_has_column(const char *table, const char *column) {
    LynDb *db = here();
    LynVal *cols = db && table && column ? lyn_db_table_info(db, table) : NULL;
    bool has = false;
    for (size_t i = 0; i < lyn_arr_len(cols); i++) has = has || lyn_strcasecmp(lyn_obj_get_str(lyn_arr_get(cols, i), "name", ""), column) == 0;
    lyn_free(cols);
    return has;
}

/* ---------------- Migrations in C ---------------- */

typedef struct { void (*fn)(void *with); void *with; } Way;
static struct { struct { char *name; Way way[2]; } *all; size_t n; } g_migrations; /* way: up, down */
static void plain(void *with) { void (*fn)(void); memcpy(&fn, with, sizeof(fn)); fn(); }

void lyn_migration_add_with(const char *file, void (*fn)(void *with), void *with, bool back) {
    const char *name = strrchr(file, '/') ? strrchr(file, '/') + 1 : file;
    size_t i = 0;
    while (i < g_migrations.n && strcmp(g_migrations.all[i].name, name) != 0) i++;
    if (i == g_migrations.n) {
        g_migrations.all = realloc(g_migrations.all, (i + 1) * sizeof(*g_migrations.all));
        memset(&g_migrations.all[g_migrations.n++], 0, sizeof(*g_migrations.all));
        g_migrations.all[i].name = lyn_strdup(name);
    }
    g_migrations.all[i].way[back] = (Way){fn, with};
}

void lyn_migration_add(const char *file, void (*fn)(void), bool back) {
    void *with = malloc(sizeof(fn)); /* for as long as the program runs, like the function */
    memcpy(with, &fn, sizeof(fn));
    lyn_migration_add_with(file, plain, with, back);
}

#ifndef LYN_MIGRATION_LACKS /* lyn_lang.h */
#define LYN_MIGRATION_LACKS(back) (back) ? "MIGRATE_DOWN { ... }" : "MIGRATE_UP { ... }"
#endif

bool lyn_migration_run(LynDb *db, const char *name, bool back, char *why, size_t cap) {
    Way is = {NULL, NULL};
    for (size_t i = 0; i < g_migrations.n; i++) if (strcmp(g_migrations.all[i].name, name) == 0) is = g_migrations.all[i].way[back];
    if (!is.fn || !db->app) { snprintf(why, cap, "%s has no %s", name, LYN_MIGRATION_LACKS(back)); return false; }
    LynReqCtx rc, *prev = lyn_cur_rc();
    LynVal *none = lyn_obj();
    size_t before = db->failures;
    int level = lyn_db_level(db);
    lyn_req_init(&rc, (LynApp *)db->app, none);
    lyn_set_cur_rc(&rc);
    is.fn(is.with);
    bool closed = lyn_db_kind(db) == LYN_MYSQL ? lyn_db_level(db) <= level : lyn_db_level(db) == level; /* (a CREATE TABLE commits there) */
    bool ok = db->failures == before && !rc.err_status && closed;
    if (!ok) snprintf(why, cap, "%s: %.400s", name, !closed ? "a transaction was left open, or closed twice" : db->failures == before ? rc.err_msg : db->last_err);
    lyn_set_cur_rc(prev);
    lyn_req_free(&rc);
    lyn_free(none);
    return ok;
}
