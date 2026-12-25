/* The query builder. Each part becomes SQL when it is added: names are checked and quoted there, values go to the bindings */
#define _POSIX_C_SOURCE 200809L
#include "lyn_query.h"
#include "lyn_cached.h"
#include "lyn_runtime.h"
#include "lyn_names.h"
#include "lyn_ascii.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#undef q_where
#undef q_or_where
#undef q_find

enum { MOST_BOUND = 900, MOST_ROWS = 500 };

/* All text of a query lives in LynVals of the request, so nobody frees it */
struct LynQuery {
    LynDb  *db;
    char   *table;           /* quoted */
    LynVal *text;            /* {select, joins, wheres, groups, orders}: SQL */
    LynVal *binds, *join_binds;
    bool    distinct, first; /* first: no condition since the last "(" */
    int     open, lock;      /* brackets; 1 for update, 2 shared */
    int64_t limit, offset;   /* -1: none */
    int     seconds;         /* its answer is kept so long */
    const void *model;       /* lyn_model.c */
    const char *id, *soft;
    int     trashed;
    char    err[400];
    bool    told;
};

/* ---------------- Values ---------------- */

LynVal *lyn_bind_int(long long n) { return lyn_p(lyn_int(n)); }
LynVal *lyn_bind_double(double d) { return lyn_p(lyn_double(d)); }
LynVal *lyn_bind_bool(bool b) { return lyn_p(lyn_bool(b)); }
LynVal *lyn_bind_str(const char *s) { return s ? lyn_p(lyn_str(s)) : NULL; }
LynVal *lyn_bind_val(const void *v) { return (LynVal *)(uintptr_t)v; }

static bool one_value(const LynVal *v) { return !v || (v->type != LYN_ARR && v->type != LYN_OBJ); }

/* ---------------- Names ---------------- */

/* One name: letters of any alphabet, digits, _ $ - and blanks inside */
static bool name_ok(const char *s, size_t n) {
    if (!n || n > 64 || s[0] == ' ' || s[n - 1] == ' ') return false;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i]) && !strchr("_$- ", s[i]) && (unsigned char)s[i] < 0x80) return false;
    return true;
}

char *lyn_db_ident(const LynDb *db, const char *name) {
    LynBuf b;
    lynbuf_init(&b);
    for (const char *p = name ? name : "";;) {
        size_t n = strcspn(p, ".");
        if (!name_ok(p, n)) { lynbuf_free(&b); return NULL; }
        char *one = lyn_strndup(p, n), *is = lyn_db_quote(db, one);
        lynbuf_puts(&b, is);
        free(one); free(is);
        if (!p[n]) return lynbuf_steal(&b);
        lynbuf_putc(&b, '.');
        p += n + 1;
    }
}

void lyn_q_fail(LynQuery *q, const char *fmt, ...) {
    if (q->err[0]) return; /* the first one counts */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(q->err, sizeof(q->err), fmt, ap);
    va_end(ap);
}

const char *q_error(LynQuery *q) { return q ? q->err : "there is no query"; }

void (*lyn_on_mistake)(LynDb *db, const char *text);

void lyn_app_mistake(LynDb *db, const char *text) {
    if (lyn_on_mistake) { lyn_on_mistake(db, text); return; }
    LynReqCtx *rc = lyn_cur_rc();
    fprintf(stderr, "[lyn] %s\n", text);
    if (db) { snprintf(db->last_err, sizeof(db->last_err), "%s", text); db->failures++; }
    if (rc) lyn_throw(500, rc->dev || is_dev() ? text : "Server error");
}

/* May it run? The first time it may not, the terminal and the visitor hear of it */
static bool fine(LynQuery *q) {
    if (!q) return false;
    if (!q->err[0] && !q->db) lyn_q_fail(q, "there is no database here");
    if (!q->err[0] && q->open) lyn_q_fail(q, LYN_SAY_OPEN " without " LYN_SAY_CLOSE);
    if (!q->err[0]) return true;
    if (!q->told) {
        q->told = true;
        char *say = lyn_fmt("query of %s: %s", q->table ? q->table : "?", q->err);
        lyn_app_mistake(q->db, say);
        if (!lyn_cur_rc()) free(say);
    }
    return false;
}

static char *ident(LynQuery *q, const char *name) {
    char *n = q->db ? lyn_db_ident(q->db, name) : NULL;
    if (!n) lyn_q_fail(q, name && strchr(name, '(') ? "\"%.100s\" can't be a name. " LYN_SAY_SELECT " takes count, sum, min, max, avg and others; write any other query with " LYN_SAY_RAW_QUERY : "\"%.100s\" can't be a name", name ? name : "");
    /* SQLite takes "nmae" for a text when there is no such column, and finds nothing; `nmae` is an error */
    for (char *p = lyn_db_kind(q->db) == LYN_SQLITE ? n : NULL; p && *p; p++) if (*p == '"') *p = '`';
    return n;
}

static const char *text_of(const LynQuery *q, const char *part) { return lyn_obj_get_str(q->text, part, ""); }

static void add(LynQuery *q, const char *part, const char *between, const char *sql) {
    LynBuf b;
    lynbuf_init(&b);
    const char *was = text_of(q, part);
    lynbuf_appendf(&b, "%s%s%s", was, *was ? between : "", sql);
    lyn_obj_set_str(q->text, part, b.data);
    lynbuf_free(&b);
}

/* teas.price, count(*), sum(teas.price); in a list also *, teas.* and AS other. What comes out is made of checked names and
 * of the functions here, so no text can become other SQL. */
static char *column(LynQuery *q, const char *s, size_t n, bool list) {
    static const char *const FN[] = {"count", "sum", "min", "max", "avg", "lower", "upper", "length", "coalesce", NULL};
    while (n && isspace((unsigned char)*s)) { s++; n--; }
    while (n && isspace((unsigned char)s[n - 1])) n--;
    char *one = lyn_strndup(s, n), *as = NULL, *sql = NULL, *in = one;
    const char *fn = NULL;
    for (size_t i = 0; list && i + 4 < n && !as; i++) if (isspace((unsigned char)one[i]) && lyn_strncasecmp(one + i + 1, "as", 2) == 0 && isspace((unsigned char)one[i + 3])) {
        one[i] = '\0';
        as = one + i + 4;
        while (isspace((unsigned char)*as)) as++;
    }
    size_t l = strlen(one);
    while (l && isspace((unsigned char)one[l - 1])) one[--l] = '\0';
    char *open = strchr(one, '(');
    if (open && l && one[l - 1] == ')') {
        *open = '\0';
        for (int i = 0; FN[i]; i++) if (lyn_strcasecmp(FN[i], one) == 0) fn = FN[i];
        one[l - 1] = '\0';
        in = open + 1;
        if (!fn) lyn_q_fail(q, "\"%.60s\" isn't one of count, sum, min, max, avg, lower, upper, length. Write such a query with " LYN_SAY_RAW_QUERY, one);
    }
    bool distinct = fn && lyn_strncasecmp(in, "distinct ", 9) == 0;
    if (distinct) in += 9;
    size_t il = strlen(in);
    if (!list && !fn) sql = ident(q, in);
    else if (strcmp(in, "*") == 0) sql = lyn_strdup("*");
    else if (il > 2 && strcmp(in + il - 2, ".*") == 0) {
        char *t = lyn_strndup(in, il - 2), *k = ident(q, t);
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_appendf(&b, "%s.*", k ? k : "");
        sql = lynbuf_steal(&b);
        free(t); free(k);
    } else sql = ident(q, in);
    LynBuf b;
    lynbuf_init(&b);
    if (sql) {
        if (fn) lynbuf_appendf(&b, "%s(%s%s)", fn, distinct ? "DISTINCT " : "", sql); else lynbuf_puts(&b, sql);
        if (as) { char *a = ident(q, as); lynbuf_appendf(&b, " AS %s", a ? a : ""); free(a); }
    }
    free(sql); free(one);
    if (!b.data) lynbuf_puts(&b, "*");
    return lynbuf_steal(&b);
}

/* "a, b.c": each checked */
static void columns(LynQuery *q, const char *part, const char *list, bool plain) {
    for (const char *p = list ? list : ""; !q->err[0];) {
        size_t n = strcspn(p, ",");
        char *one = NULL;
        if (plain) { char *raw = lyn_strndup(p, n), *t = lyn_trim_alloc(raw); one = ident(q, t); free(raw); free(t); }
        else one = column(q, p, n, true);
        if (one) add(q, part, ", ", one);
        free(one);
        if (!p[n]) break;
        p += n + 1;
    }
}

/* ---------------- Building ---------------- */

LynQuery *lyn_query(LynDb *db, const char *table) {
    LynQuery *q = (LynQuery *)calloc(1, sizeof(LynQuery));
    lyn_pstr((char *)q); /* goes with the request, as all it holds */
    q->db = db;
    q->text = lyn_p(lyn_obj());
    q->binds = lyn_p(lyn_arr());
    q->limit = q->offset = -1;
    q->first = true;
    q->table = db ? ident(q, table) : NULL;
    if (q->table) lyn_pstr(q->table);
    return q;
}

LynQuery *db_table(const char *table) {
    LynReqCtx *rc = lyn_cur_rc();
    return lyn_query(rc && rc->app ? rc->app->db : NULL, table);
}

LynDb *lyn_q_db(LynQuery *q) { return q->db; }
const void *lyn_q_model(const LynQuery *q) { return q->model; }
void lyn_q_set_model(LynQuery *q, const void *model, const char *id, const char *soft, int trashed) { q->model = model; q->id = id; q->soft = soft; q->trashed = trashed; }
int lyn_q_open_groups(const LynQuery *q) { return q->open; }

LynQuery *q_select(LynQuery *q, const char *list) { columns(q, "select", list, false); return q; }
LynQuery *q_distinct(LynQuery *q) { q->distinct = true; return q; }

static void condition(LynQuery *q, bool or_, const char *sql) {
    add(q, "wheres", q->first ? "" : or_ ? " OR " : " AND ", sql);
    q->first = false;
}

static LynQuery *where(LynQuery *q, bool or_, const char *col, const char *op, const LynVal *v) {
    static const char *const OPS[] = {"=", "!=", "<>", "<", "<=", ">", ">=", "like", "not like", NULL};
    const char *is = NULL;
    for (int i = 0; OPS[i]; i++) if (op && lyn_strcasecmp(OPS[i], op) == 0) is = OPS[i];
    if (!is) { lyn_q_fail(q, "\"%.40s\" isn't an operator. There are = != <> < <= > >= like and not like", op ? op : ""); return q; }
    if (!one_value(v)) { lyn_q_fail(q, LYN_SAY_WHERE " got a list: use " LYN_SAY_WHERE_IN, col ? col : ""); return q; }
    char *name = ident(q, col);
    if (!name) return q;
    LynBuf b;
    lynbuf_init(&b);
    if (!v || v->type == LYN_NULL) {
        bool eq = strcmp(is, "=") == 0;
        if (!eq && strcmp(is, "!=") != 0 && strcmp(is, "<>") != 0) lyn_q_fail(q, LYN_SAY_WHERE_IS " got " LYN_SAY_NULL ": only = and != know what to do with it", col, is);
        lynbuf_appendf(&b, "%s IS %sNULL", name, eq ? "" : "NOT ");
    } else {
        lynbuf_appendf(&b, "%s %s ?", name, is[0] == 'l' ? "LIKE" : is[0] == 'n' ? "NOT LIKE" : is);
        lyn_arr_push(q->binds, lyn_clone(v));
    }
    condition(q, or_, b.data);
    lynbuf_free(&b);
    free(name);
    return q;
}

LynQuery *q_where(LynQuery *q, const char *col, const char *op, const LynVal *v) { return where(q, false, col, op, v); }
LynQuery *q_or_where(LynQuery *q, const char *col, const char *op, const LynVal *v) { return where(q, true, col, op, v); }

static LynQuery *in_list(LynQuery *q, const char *col, const LynVal *values, bool not_) {
    char *name = ident(q, col);
    if (!name) return q;
    if (values && values->type != LYN_ARR) lyn_q_fail(q, not_ ? LYN_SAY_WHERE_NOT_IN_OF " needs a list" : LYN_SAY_WHERE_IN_OF " needs a list", col);
    LynBuf b;
    lynbuf_init(&b);
    if (!lyn_arr_len(values)) lynbuf_puts(&b, not_ ? "1 = 1" : "1 = 0");
    else {
        lynbuf_appendf(&b, "%s %sIN (", name, not_ ? "NOT " : "");
        for (size_t i = 0; i < lyn_arr_len(values); i++) {
            const LynVal *v = lyn_arr_get(values, i);
            if (!one_value(v)) lyn_q_fail(q, LYN_SAY_WHERE_IN_OF ": item %zu is a list or " LYN_SAY_OBJECT, col, i);
            lynbuf_puts(&b, i ? ", ?" : "?");
            lyn_arr_push(q->binds, lyn_clone(v));
        }
        lynbuf_putc(&b, ')');
    }
    condition(q, false, b.data);
    lynbuf_free(&b);
    free(name);
    return q;
}

LynQuery *q_where_in(LynQuery *q, const char *col, const LynVal *values) { return in_list(q, col, values, false); }
LynQuery *q_where_not_in(LynQuery *q, const char *col, const LynVal *values) { return in_list(q, col, values, true); }
LynQuery *q_where_null(LynQuery *q, const char *col) { return where(q, false, col, "=", NULL); }
LynQuery *q_where_not_null(LynQuery *q, const char *col) { return where(q, false, col, "!=", NULL); }

static LynQuery *open(LynQuery *q, bool or_) {
    condition(q, or_, "(");
    q->first = true;
    q->open++;
    return q;
}
LynQuery *q_open(LynQuery *q) { return open(q, false); }
LynQuery *q_or_open(LynQuery *q) { return open(q, true); }

LynQuery *q_close(LynQuery *q) {
    if (!q->open) { lyn_q_fail(q, LYN_SAY_CLOSE " without " LYN_SAY_OPEN); return q; }
    if (q->first) add(q, "wheres", "", "1 = 1"); /* nothing in them */
    add(q, "wheres", "", ")");
    q->open--;
    q->first = false;
    return q;
}

LynQuery *lyn_q_together(LynQuery *q) {
    const char *w = text_of(q, "wheres");
    if (!*w || q->open) return q;
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "(%s)", w);
    lyn_obj_set_str(q->text, "wheres", b.data);
    lynbuf_free(&b);
    return q;
}

static LynQuery *join(LynQuery *q, const char *kind, const char *table, const char *first, const char *op, const char *second) {
    static const char *const OPS[] = {"=", "!=", "<>", "<", "<=", ">", ">=", NULL};
    bool known = false;
    for (int i = 0; OPS[i]; i++) known = known || (op && strcmp(OPS[i], op) == 0);
    if (!known) { lyn_q_fail(q, "\"%.40s\" isn't an operator for a join", op ? op : ""); return q; }
    char *t = ident(q, table), *a = ident(q, first), *c = ident(q, second);
    if (t && a && c) {
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_appendf(&b, " %s JOIN %s ON %s %s %s", kind, t, a, op, c);
        add(q, "joins", "", b.data);
        lynbuf_free(&b);
    }
    free(t); free(a); free(c);
    return q;
}
LynQuery *q_join(LynQuery *q, const char *table, const char *first, const char *op, const char *second) { return join(q, "INNER", table, first, op, second); }
LynQuery *q_left_join(LynQuery *q, const char *table, const char *first, const char *op, const char *second) { return join(q, "LEFT", table, first, op, second); }

LynQuery *q_group_by(LynQuery *q, const char *list) { columns(q, "groups", list, true); return q; }

LynQuery *q_order_by(LynQuery *q, const char *col, const char *direction) {
    bool desc = direction && lyn_strcasecmp(direction, "desc") == 0;
    if (direction && !desc && lyn_strcasecmp(direction, "asc") != 0) { lyn_q_fail(q, "the order is \"asc\" or \"desc\", not \"%.40s\"", direction); return q; }
    char *n = column(q, col ? col : "", col ? strlen(col) : 0, false);
    if (!q->err[0]) { add(q, "orders", ", ", n); if (desc) add(q, "orders", "", " DESC"); }
    free(n);
    return q;
}

LynQuery *q_limit(LynQuery *q, int64_t n) { if (n < 0) lyn_q_fail(q, "a limit can't be below 0"); q->limit = n; return q; }
LynQuery *q_offset(LynQuery *q, int64_t n) { if (n < 0) lyn_q_fail(q, "an offset can't be below 0"); q->offset = n; return q; }
LynQuery *q_lock_for_update(LynQuery *q) { q->lock = 1; return q; }
LynQuery *q_shared_lock(LynQuery *q) { q->lock = 2; return q; }
LynQuery *q_cached(LynQuery *q, int seconds) { if (seconds < 0) lyn_q_fail(q, "an answer can't be kept for less than 0 seconds"); q->seconds = seconds; return q; }

/* ---------------- Reading ---------------- */

/* The condition of a model stands beside all others, so an OR among them can't go round it */
static void wheres(const LynQuery *q, LynBuf *b) {
    const char *w = text_of(q, "wheres");
    if (q->soft && q->trashed != 2) {
        char *c = lyn_db_quote(q->db, q->soft);
        lynbuf_appendf(b, " WHERE %s.%s IS %sNULL", q->table, c, q->trashed ? "NOT " : "");
        if (*w) lynbuf_appendf(b, " AND (%s)", w);
        free(c);
    } else if (*w) lynbuf_appendf(b, " WHERE %s", w);
}

/* columns NULL: those of q_select */
static void select_sql(const LynQuery *q, const char *columns_, bool whole, LynBuf *b) {
    const char *sel = text_of(q, "select"), *g = text_of(q, "groups"), *o = text_of(q, "orders");
    lynbuf_appendf(b, "SELECT %s%s FROM %s%s", q->distinct ? "DISTINCT " : "", columns_ ? columns_ : *sel ? sel : "*", q->table, text_of(q, "joins"));
    wheres(q, b);
    if (*g) lynbuf_appendf(b, " GROUP BY %s", g);
    if (*o && whole) lynbuf_appendf(b, " ORDER BY %s", o);
    if (!whole) return;
    if (q->limit >= 0) lynbuf_appendf(b, " LIMIT %lld", (long long)q->limit);
    else if (q->offset > 0 && lyn_db_kind(q->db) != LYN_PGSQL) lynbuf_puts(b, " LIMIT 9223372036854775807"); /* no OFFSET without one */
    if (q->offset > 0) lynbuf_appendf(b, " OFFSET %lld", (long long)q->offset);
    if (q->lock && lyn_db_kind(q->db) != LYN_SQLITE) lynbuf_puts(b, q->lock == 1 ? " FOR UPDATE" : lyn_db_kind(q->db) == LYN_PGSQL ? " FOR SHARE" : " LOCK IN SHARE MODE");
}

LynVal *q_sql(LynQuery *q) {
    LynVal *o = lyn_p(lyn_obj());
    if (!fine(q)) return o;
    LynBuf b;
    lynbuf_init(&b);
    select_sql(q, NULL, true, &b);
    lyn_obj_set_str(o, "sql", b.data);
    lyn_obj_set(o, "bindings", lyn_clone(q->binds));
    lynbuf_free(&b);
    return o;
}

static LynVal *read_rows(LynQuery *q, const char *columns_) {
    if (!fine(q)) return lyn_p(lyn_arr());
    LynBuf b;
    lynbuf_init(&b);
    select_sql(q, columns_, true, &b);
    LynVal *rows = lyn_db_query_cached(q->db, q->lock ? 0 : q->seconds, b.data, q->binds);
    lynbuf_free(&b);
    return lyn_p(rows);
}

LynVal *q_get(LynQuery *q) { return read_rows(q, NULL); }

LynVal *q_first(LynQuery *q) {
    if (!q) return NULL;
    int64_t was = q->limit;
    if (was != 0) q->limit = 1;
    LynVal *rows = q_get(q);
    q->limit = was;
    return lyn_arr_get(rows, 0);
}

/* What is added for one reading only goes afterwards, so that q can be used again */
typedef struct { char *wheres; size_t binds; bool first; } Mark;
static Mark mark(LynQuery *q) { return (Mark){lyn_strdup(text_of(q, "wheres")), lyn_arr_len(q->binds), q->first}; }
static void back(LynQuery *q, Mark m) {
    lyn_obj_set_str(q->text, "wheres", m.wheres);
    while (lyn_arr_len(q->binds) > m.binds) lyn_free(q->binds->u.a.items[--q->binds->u.a.len]);
    q->first = m.first;
    free(m.wheres);
}

LynVal *q_find(LynQuery *q, const LynVal *id) {
    if (!q || !id || id->type == LYN_NULL) return NULL;
    Mark m = mark(q);
    lyn_q_together(q);
    where(q, false, q->id ? q->id : "id", "=", id);
    LynVal *row = q_first(q);
    back(q, m);
    return row;
}

/* The one column of a row, whatever the database calls it */
static LynVal *cell(const LynVal *row) { return row && row->type == LYN_OBJ && row->u.o.len ? row->u.o.entries[0].val : NULL; }

static LynVal *read_columns(LynQuery *q, const char *a, const char *b) {
    char *x = column(q, a ? a : "", a ? strlen(a) : 0, false), *y = b ? ident(q, b) : NULL;
    LynBuf s;
    lynbuf_init(&s);
    if (!q->err[0]) lynbuf_appendf(&s, y ? "%s AS lyn_a, %s AS lyn_b" : "%s AS lyn_a", x, y);
    LynVal *rows = read_rows(q, s.data ? s.data : "*");
    lynbuf_free(&s);
    free(x); free(y);
    return rows;
}

LynVal *q_value(LynQuery *q, const char *col) {
    if (!q) return NULL;
    int64_t was = q->limit;
    if (was != 0) q->limit = 1;
    static const char *const ALL[] = {"count(", "sum(", "min(", "max(", "avg("};
    char *orders = NULL; /* one number of all rows: PostgreSQL refuses an order then */
    for (size_t i = 0; i < 5 && col && !*text_of(q, "groups"); i++) if (lyn_strncasecmp(col, ALL[i], strlen(ALL[i])) == 0) orders = lyn_strdup(text_of(q, "orders"));
    if (orders) lyn_obj_set_str(q->text, "orders", "");
    LynVal *rows = read_columns(q, col, NULL);
    if (orders) lyn_obj_set_str(q->text, "orders", orders);
    free(orders);
    q->limit = was;
    return cell(lyn_arr_get(rows, 0));
}

LynVal *q_pluck(LynQuery *q, const char *col) {
    LynVal *out = lyn_p(lyn_arr());
    if (!q) return out;
    LynVal *rows = read_columns(q, col, NULL);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) lyn_arr_push(out, lyn_clone(cell(lyn_arr_get(rows, i))));
    return out;
}

LynVal *q_pluck_by(LynQuery *q, const char *col, const char *key) {
    LynVal *out = lyn_p(lyn_obj());
    if (!q) return out;
    LynVal *rows = read_columns(q, col, key);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        const LynVal *r = lyn_arr_get(rows, i);
        char *k = lyn_to_cstr_alloc(lyn_obj_get(r, "lyn_b"));
        lyn_obj_set(out, k, lyn_clone(lyn_obj_get(r, "lyn_a")));
        free(k);
    }
    return out;
}

/* Of the rows without limit and offset: with distinct and groups, those that q_get would give */
static int64_t count_all(LynQuery *q) {
    if (!fine(q)) return -1;
    LynBuf b;
    lynbuf_init(&b);
    if (q->distinct || *text_of(q, "groups")) {
        lynbuf_puts(&b, "SELECT COUNT(*) AS n FROM (");
        select_sql(q, NULL, false, &b);
        lynbuf_puts(&b, ") AS lyn_all");
    } else select_sql(q, "COUNT(*) AS n", false, &b);
    LynVal *rows = lyn_db_try_cached(q->db, q->lock ? 0 : q->seconds, b.data, q->binds);
    lynbuf_free(&b);
    int64_t n = rows ? lyn_to_int(cell(lyn_arr_get(rows, 0))) : -1;
    lyn_free(rows);
    return n;
}

int64_t q_count(LynQuery *q) {
    int64_t n = q ? count_all(q) : -1;
    if (n < 0) return n;
    if (q->offset > 0) n = n > q->offset ? n - q->offset : 0;
    return q->limit >= 0 && n > q->limit ? q->limit : n;
}

bool q_exists(LynQuery *q) {
    if (!q) return false;
    int64_t was = q->limit;
    if (was != 0) q->limit = 1;
    LynVal *rows = read_rows(q, *text_of(q, "groups") || q->distinct ? NULL : "1 AS one");
    q->limit = was;
    return lyn_arr_len(rows) > 0;
}

LynVal *q_paginate(LynQuery *q, int64_t per_page, int64_t page) {
    LynVal *out = lyn_p(lyn_obj());
    if (per_page < 1) per_page = 1;
    if (page < 1) page = 1;
    if (page > INT64_MAX / per_page - 1) page = INT64_MAX / per_page - 1;
    int64_t total = q ? count_all(q) : -1, limit = q ? q->limit : -1, offset = q ? q->offset : -1;
    if (total < 0) total = 0;
    LynVal *items = lyn_p(lyn_arr());
    if (q && total) { q->limit = per_page; q->offset = (page - 1) * per_page; items = q_get(q); q->limit = limit; q->offset = offset; }
    int64_t last = total ? (total - 1) / per_page + 1 : 1;
    lyn_obj_set(out, "items", lyn_clone(items));
    lyn_obj_set_int(out, "total", total);
    lyn_obj_set_int(out, "page", page);
    lyn_obj_set_int(out, "perPage", per_page);
    lyn_obj_set_int(out, "lastPage", last);
    lyn_obj_set_bool(out, "hasMore", page < last);
    return out;
}

/* ---------------- Writing ---------------- */

bool lyn_q_plain(LynQuery *q, const char *what) {
    const char *part = q->limit >= 0 ? LYN_SAY_LIMIT : q->offset >= 0 ? LYN_SAY_OFFSET : *text_of(q, "joins") ? LYN_SAY_JOIN : *text_of(q, "groups") ? LYN_SAY_GROUP_BY : NULL;
    if (part) lyn_q_fail(q, "%s can't follow %s, which it would leave out: pick the ids first " LYN_SAY_IDS_FIRST, what, part);
    return !part;
}

static int64_t run(LynQuery *q, LynBuf *sql, const LynVal *binds) {
    int64_t n = lyn_db_exec(q->db, sql->data, binds);
    lynbuf_free(sql);
    return n;
}

static bool put_value(LynQuery *q, LynVal *binds, const char *col, const LynVal *v) {
    if (!one_value(v)) { lyn_q_fail(q, "\"%.60s\" got a list or " LYN_SAY_OBJECT ": a column takes one value. " LYN_SAY_TO_JSON " makes a text of it", col); return false; }
    lyn_arr_push(binds, v ? lyn_clone(v) : lyn_null());
    return true;
}

/* INSERT INTO t (a, b) VALUES (?, ?), (?, ?) for rows[from ... to) */
static bool insert_sql(LynQuery *q, const LynVal *rows, size_t from, size_t to, LynBuf *b, LynVal *binds) {
    const LynVal *first = lyn_arr_get(rows, 0);
    if (!first || first->type != LYN_OBJ || !first->u.o.len) { lyn_q_fail(q, "what is inserted has to be " LYN_SAY_OBJECT " with the columns, or a list of them"); return false; }
    size_t nc = first->u.o.len;
    lynbuf_appendf(b, "INSERT INTO %s (", q->table);
    for (size_t c = 0; c < nc; c++) { char *n = ident(q, first->u.o.entries[c].key); lynbuf_appendf(b, "%s%s", c ? ", " : "", n ? n : ""); free(n); }
    lynbuf_puts(b, ") VALUES ");
    for (size_t r = from; r < to; r++) {
        const LynVal *row = lyn_arr_get(rows, r);
        if (!row || row->type != LYN_OBJ || row->u.o.len != nc) { lyn_q_fail(q, "row %zu has other columns than the first one", r + 1); return false; }
        lynbuf_puts(b, r > from ? ", (" : "(");
        for (size_t c = 0; c < nc; c++) {
            const char *key = first->u.o.entries[c].key;
            if (!lyn_obj_has(row, key)) { lyn_q_fail(q, "row %zu has no \"%.60s\", which the first one has", r + 1, key); return false; }
            lynbuf_puts(b, c ? ", ?" : "?");
            if (!put_value(q, binds, key, lyn_obj_get(row, key))) return false;
        }
        lynbuf_putc(b, ')');
    }
    return !q->err[0];
}

/* Rows in parts, since a statement takes only so many values: all or none */
static int64_t insert_all(LynQuery *q, const LynVal *data, const char *more) {
    if (!fine(q)) return -1;
    LynVal *one = NULL;
    if (data && data->type == LYN_OBJ) { one = lyn_arr(); lyn_arr_push(one, lyn_clone(data)); data = one; }
    size_t n = lyn_arr_len(data), nc = n && lyn_arr_get(data, 0)->type == LYN_OBJ ? lyn_arr_get(data, 0)->u.o.len : 0, each = nc ? MOST_BOUND / nc : 1;
    if (!data || !n) { lyn_free(one); return 0; }
    if (each < 1) each = 1;
    if (each > MOST_ROWS) each = MOST_ROWS;
    int64_t total = 0;
    bool many = n > each, ok = !many || lyn_db_begin(q->db), began = many && ok;
    for (size_t from = 0; ok && from < n; from += each) {
        LynBuf b;
        lynbuf_init(&b);
        LynVal *binds = lyn_arr();
        int64_t got = -1;
        if (insert_sql(q, data, from, from + each < n ? from + each : n, &b, binds)) {
            if (more) lynbuf_puts(&b, more);
            got = run(q, &b, binds);
        } else lynbuf_free(&b);
        lyn_free(binds);
        ok = got >= 0;
        total += got;
    }
    if (began && !(ok ? lyn_db_commit(q->db) : lyn_db_rollback(q->db))) ok = false;
    lyn_free(one);
    if (q->err[0]) fine(q);
    return ok ? total : -1;
}

int64_t q_insert(LynQuery *q, const LynVal *rows) { return q ? insert_all(q, rows, NULL) : -1; }

int64_t q_insert_id(LynQuery *q, const LynVal *row) {
    if (!q || !fine(q)) return -1;
    if (!row || row->type != LYN_OBJ) { lyn_q_fail(q, LYN_SAY_INSERT_ID " takes one row"); fine(q); return -1; }
    LynVal *rows = lyn_arr(), *binds = lyn_arr();
    lyn_arr_push(rows, lyn_clone(row));
    LynBuf b;
    lynbuf_init(&b);
    int64_t id = -1;
    if (insert_sql(q, rows, 0, 1, &b, binds)) id = lyn_db_insert(q->db, b.data, binds, q->id ? q->id : "id"); else fine(q);
    lynbuf_free(&b);
    lyn_free(rows); lyn_free(binds);
    return id;
}

/* The bindings of SET come first, then those of WHERE */
static int64_t change(LynQuery *q, LynBuf *b, LynVal *binds) {
    wheres(q, b);
    for (size_t i = 0; i < lyn_arr_len(q->binds); i++) lyn_arr_push(binds, lyn_clone(lyn_arr_get(q->binds, i)));
    int64_t n = fine(q) ? run(q, b, binds) : -1;
    lyn_free(binds);
    return n;
}

int64_t q_update(LynQuery *q, const LynVal *values) {
    if (!q || !lyn_q_plain(q, LYN_SAY_UPDATE) || !fine(q)) { if (q) fine(q); return -1; }
    if (!values || values->type != LYN_OBJ) { lyn_q_fail(q, LYN_SAY_UPDATE " takes " LYN_SAY_OBJECT " with the columns"); fine(q); return -1; }
    if (!values->u.o.len) return 0;
    LynBuf b;
    lynbuf_init(&b);
    LynVal *binds = lyn_arr();
    lynbuf_appendf(&b, "UPDATE %s SET ", q->table);
    for (size_t i = 0; i < values->u.o.len; i++) {
        char *n = ident(q, values->u.o.entries[i].key);
        lynbuf_appendf(&b, "%s%s = ?", i ? ", " : "", n ? n : "");
        free(n);
        put_value(q, binds, values->u.o.entries[i].key, values->u.o.entries[i].val);
    }
    int64_t n = change(q, &b, binds);
    if (n < 0) lynbuf_free(&b);
    return n;
}

static int64_t step(LynQuery *q, const char *what, const char *col, double by) {
    if (!q || !lyn_q_plain(q, what) || !fine(q)) { if (q) fine(q); return -1; }
    char *n = ident(q, col);
    LynBuf b;
    lynbuf_init(&b);
    LynVal *binds = lyn_arr();
    lynbuf_appendf(&b, "UPDATE %s SET %s = %s + ?", q->table, n ? n : "", n ? n : "");
    if (!isfinite(by)) lyn_q_fail(q, "%s needs a number", what);
    lyn_arr_push(binds, by == floor(by) && fabs(by) < 9e15 ? lyn_int((int64_t)by) : lyn_double(by));
    free(n);
    int64_t got = change(q, &b, binds);
    if (got < 0) lynbuf_free(&b);
    return got;
}
int64_t q_increment(LynQuery *q, const char *col, double by) { return step(q, LYN_SAY_INCREMENT, col, by); }
int64_t q_decrement(LynQuery *q, const char *col, double by) { return step(q, LYN_SAY_DECREMENT, col, -by); }

int64_t q_delete(LynQuery *q) {
    if (!q || !lyn_q_plain(q, LYN_SAY_DELETE) || !fine(q)) { if (q) fine(q); return -1; }
    LynBuf b;
    lynbuf_init(&b);
    LynVal *binds = lyn_arr();
    if (q->soft) { /* a model that keeps its deleted rows */
        char *c = lyn_db_quote(q->db, q->soft), t[24];
        time_t s = time(NULL);
        struct tm tm;
        gmtime_r(&s, &tm);
        strftime(t, sizeof(t), "%Y-%m-%d %H:%M:%S", &tm);
        lynbuf_appendf(&b, "UPDATE %s SET %s = ?", q->table, c);
        lyn_arr_push(binds, lyn_str(t));
        free(c);
    } else lynbuf_appendf(&b, "DELETE FROM %s", q->table);
    int64_t n = change(q, &b, binds);
    if (n < 0) lynbuf_free(&b);
    return n;
}

static bool listed(const char *list, const char *name) {
    for (const char *p = list; p;) {
        while (*p == ' ') p++;
        size_t n = strcspn(p, ",");
        while (n && p[n - 1] == ' ') n--;
        if (n == strlen(name) && strncmp(p, name, n) == 0) return true;
        p = strchr(p, ',');
        if (p) p++;
    }
    return false;
}

int64_t q_upsert(LynQuery *q, const LynVal *rows, const char *unique_by, const char *update) {
    if (!q || !fine(q)) return -1;
    const LynVal *first = rows && rows->type == LYN_ARR ? lyn_arr_get(rows, 0) : rows;
    if (rows && rows->type == LYN_ARR && !lyn_arr_len(rows)) return 0;
    if (!first || first->type != LYN_OBJ || !unique_by || !*unique_by) { lyn_q_fail(q, LYN_SAY_UPSERT " needs rows, and the columns that make one unique"); fine(q); return -1; }
    bool my = lyn_db_kind(q->db) == LYN_MYSQL, any = false;
    LynBuf b;
    lynbuf_init(&b);
    if (my) lynbuf_puts(&b, " ON DUPLICATE KEY UPDATE ");
    else {
        LynQuery *names = lyn_query(q->db, "x"); /* only to check them */
        columns(names, "groups", unique_by, true);
        if (names->err[0]) lyn_q_fail(q, "%s", names->err);
        lynbuf_appendf(&b, " ON CONFLICT (%s) DO UPDATE SET ", text_of(names, "groups"));
    }
    for (size_t i = 0; i < first->u.o.len; i++) {
        const char *key = first->u.o.entries[i].key;
        if (update ? !listed(update, key) : listed(unique_by, key)) continue;
        char *n = ident(q, key);
        if (n) lynbuf_appendf(&b, my ? "%s%s = VALUES(%s)" : "%s%s = excluded.%s", any ? ", " : "", n, n);
        free(n);
        any = true;
    }
    if (!any) { /* nothing to change: a row that is there stays */
        char *u = NULL, *one = lyn_strndup(unique_by, strcspn(unique_by, ",")), *t = lyn_trim_alloc(one);
        u = ident(q, t);
        if (my) lynbuf_appendf(&b, "%s = %s", u ? u : "", u ? u : "");
        else { char *cut = strstr(b.data, " DO UPDATE"); if (cut) { b.len = (size_t)(cut - b.data); b.data[b.len] = '\0'; } lynbuf_puts(&b, " DO NOTHING"); }
        free(u); free(one); free(t);
    }
    int64_t n = fine(q) ? insert_all(q, rows, b.data) : -1;
    lynbuf_free(&b);
    return n;
}
