/* Models on top of the query builder */
#define _POSIX_C_SOURCE 200809L
#include "lyn_model.h"
#include "lyn_runtime.h"
#include "lyn_names.h"
#include "lyn_ascii.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#undef q_where
#undef q_or_where
#undef q_find
#undef model_find
#undef model_find_or_fail
#undef record_set
#undef record_attach
#undef record_detach
#undef record_sync

enum { MOST_KEYS = 900, MOST_DEEP = 8 };

struct LynRecord {
    const LynModel *m;
    LynDb  *db;
    LynVal *is, *was;  /* its values; those of the table */
    bool    there;     /* the table has it */
};

static const char *id_of(const LynModel *m) { return m->id ? m->id : "id"; }
static LynDb *here(void) { LynReqCtx *rc = lyn_cur_rc(); return rc && rc->app ? rc->app->db : NULL; }

static LynVal *now(void) {
    char t[24];
    time_t s = time(NULL);
    struct tm tm;
    gmtime_r(&s, &tm);
    strftime(t, sizeof(t), "%Y-%m-%d %H:%M:%S", &tm);
    return lyn_p(lyn_str(t));
}

/* The word behind name in "name: word, other: word", or for a list without words whether it is there */
static bool in_list(const char *list, const char *name, char *word, size_t cap) {
    size_t n = strlen(name);
    for (const char *p = list ? list : ""; *p;) {
        while (isspace((unsigned char)*p) || *p == ',') p++;
        size_t l = strcspn(p, ",: \t\n");
        const char *end = p + strcspn(p, ",");
        if (l && l == n && strncmp(p, name, n) == 0) {
            const char *w = p + l;
            while (w < end && (isspace((unsigned char)*w) || *w == ':')) w++;
            size_t wl = (size_t)(end - w);
            while (wl && isspace((unsigned char)w[wl - 1])) wl--;
            if (word) snprintf(word, cap, "%.*s", (int)(wl < cap ? wl : cap - 1), w);
            return true;
        }
        p = end;
    }
    return false;
}

/* A value as the app sees it */
static LynVal *cast(const LynModel *m, const char *column, const LynVal *v) {
    char to[16] = "";
    if (!v || v->type == LYN_NULL || !in_list(m->casts, column, to, sizeof(to))) return v ? lyn_clone(v) : lyn_null();
    if (strcmp(to, "bool") == 0) return lyn_bool(v->type == LYN_STR ? lyn_to_int(v) != 0 || strcmp(lyn_as_str(v, ""), "true") == 0 || strcmp(lyn_as_str(v, ""), "on") == 0 || strcmp(lyn_as_str(v, ""), "t") == 0 : lyn_is_truthy(v));
    if (strcmp(to, "int") == 0) return lyn_int(lyn_to_int(v));
    if (strcmp(to, "float") == 0) return lyn_double(lyn_to_double(v));
    if (strcmp(to, "json") == 0 && v->type == LYN_STR) { LynVal *j = lyn_json_parse(lyn_as_str(v, ""), NULL, 0); return j ? j : lyn_clone(v); }
    if (strcmp(to, "json") != 0) fprintf(stderr, "[lyn] model of %s: \"%s\" isn't a cast. There are bool, int, float and json\n", m->table, to);
    return lyn_clone(v);
}

/* and as the table takes it */
static LynVal *for_table(const LynModel *m, const char *column, const LynVal *v) {
    char to[16] = "";
    if (v && v->type != LYN_NULL && in_list(m->casts, column, to, sizeof(to)) && strcmp(to, "json") == 0) {
        char *t = lyn_json_stringify(v);
        LynVal *s = lyn_str(t);
        free(t);
        return s;
    }
    return v ? lyn_clone(v) : lyn_null();
}

static LynVal *cast_row(const LynModel *m, const LynVal *row) {
    if (!row || row->type != LYN_OBJ) return lyn_obj();
    LynVal *o = lyn_obj();
    for (size_t i = 0; i < row->u.o.len; i++) lyn_obj_set(o, row->u.o.entries[i].key, cast(m, row->u.o.entries[i].key, row->u.o.entries[i].val));
    return o;
}

static void hide(const LynModel *m, LynVal *row) {
    for (size_t i = row->u.o.len; i-- > 0;) if (in_list(m->hidden, row->u.o.entries[i].key, NULL, 0)) { char *k = lyn_strdup(row->u.o.entries[i].key); lyn_obj_del(row, k); free(k); }
}

/* ---------------- Queries ---------------- */

static LynQuery *query(const LynModel *m, LynDb *db, int trashed) {
    LynQuery *q = lyn_query(db, m->table);
    lyn_q_set_model(q, m, id_of(m), m->soft_deletes ? "deleted_at" : NULL, trashed);
    if (trashed == 1 && !m->soft_deletes) lyn_q_fail(q, LYN_SAY_ONLY_TRASHED ": this model has no " LYN_SAY_SOFT_DELETES);
    return q;
}
LynQuery *model_query(const LynModel *m) { return query(m, here(), 0); }
LynQuery *model_with_trashed(const LynModel *m) { return query(m, here(), 2); }
LynQuery *model_only_trashed(const LynModel *m) { return query(m, here(), 1); }

static const LynRelation *relation(const LynModel *m, const char *name, size_t n) {
    for (const LynRelation *r = m->relations; r && r->name; r++) if (strlen(r->name) == n && strncmp(r->name, name, n) == 0) return r;
    return NULL;
}

static bool complete(const LynRelation *r) { return r->model && r->key && (r->kind != MANY_TO_MANY || (r->through && r->other)); }

static void add_unique(LynVal *keys, LynVal *seen, const LynVal *v) {
    if (!v || v->type == LYN_NULL || v->type == LYN_ARR || v->type == LYN_OBJ) return;
    char *k = lyn_to_cstr_alloc(v);
    if (!lyn_obj_has(seen, k)) { lyn_obj_set(seen, k, lyn_null()); lyn_arr_push(keys, lyn_clone(v)); }
    free(k);
}

/* The rows of q where column is one of keys, in as many queries as the number of keys needs */
static LynVal *rows_of(LynQuery *(*make)(const void *), const void *what, const char *column, const LynVal *keys, const char *order) {
    LynVal *all = lyn_p(lyn_arr());
    for (size_t from = 0; from < lyn_arr_len(keys); from += MOST_KEYS) {
        LynVal *part = lyn_p(lyn_arr());
        for (size_t i = from; i < from + MOST_KEYS && i < lyn_arr_len(keys); i++) lyn_arr_push(part, lyn_clone(lyn_arr_get(keys, i)));
        LynQuery *q = q_where_in(make(what), column, part);
        if (order) q_order_by(q, order, "asc");
        LynVal *got = q_get(q);
        for (size_t i = 0; i < lyn_arr_len(got); i++) lyn_arr_push(all, lyn_clone(lyn_arr_get(got, i)));
    }
    return all;
}
typedef struct { const LynModel *m; LynDb *db; const char *table; } Of;
static LynQuery *of_model(const void *w) { const Of *o = w; return query(o->m, o->db, 0); }
static LynQuery *of_table(const void *w) { const Of *o = w; return lyn_query(o->db, o->table); }

static bool eager(LynDb *db, const LynModel *m, LynVal *rows, const char *with, int deep);

/* {key: [rows]} without the hidden columns */
static LynVal *by_key(const LynVal *rows, const char *column, const LynModel *m) {
    LynVal *map = lyn_p(lyn_obj());
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        LynVal *row = lyn_arr_get(rows, i);
        char *k = lyn_to_cstr_alloc(lyn_obj_get(row, column));
        LynVal *list = lyn_obj_get(map, k), *shown = lyn_clone(row);
        if (!list) { list = lyn_arr(); lyn_obj_set(map, k, list); list = lyn_obj_get(map, k); }
        if (m) hide(m, shown);
        lyn_arr_push(list, shown);
        free(k);
    }
    return map;
}

static LynVal *at_key(const LynVal *map, const LynVal *v) {
    char *k = lyn_to_cstr_alloc(v);
    LynVal *got = v ? lyn_obj_get(map, k) : NULL;
    free(k);
    return got;
}

/* One relation of all rows: one query, for MANY_TO_MANY two */
static bool load(LynDb *db, const LynModel *m, LynVal *rows, const LynRelation *r, const char *rest, int deep) {
    if (!complete(r)) { fprintf(stderr, "[lyn] relation %s of %s: it needs " LYN_SAY_RELATION_NEEDS "\n", r->name, m->table); return false; }
    LynVal *keys = lyn_p(lyn_arr()), *seen = lyn_p(lyn_obj());
    const char *mine = r->kind == BELONGS_TO ? r->key : id_of(m), *theirs = r->kind == BELONGS_TO || r->kind == MANY_TO_MANY ? id_of(r->model) : r->key;
    for (size_t i = 0; i < lyn_arr_len(rows); i++) add_unique(keys, seen, lyn_obj_get(lyn_arr_get(rows, i), mine));
    LynVal *between = NULL;
    Of of = {r->model, db, r->through};
    if (r->kind == MANY_TO_MANY) {
        between = rows_of(of_table, &of, r->key, keys, NULL);
        keys = lyn_p(lyn_arr());
        seen = lyn_p(lyn_obj());
        for (size_t i = 0; i < lyn_arr_len(between); i++) add_unique(keys, seen, lyn_obj_get(lyn_arr_get(between, i), r->other));
    }
    LynVal *raw = rows_of(of_model, &of, theirs, keys, id_of(r->model)), *there = lyn_p(lyn_arr());
    for (size_t i = 0; i < lyn_arr_len(raw); i++) lyn_arr_push(there, cast_row(r->model, lyn_arr_get(raw, i)));
    if (rest && !eager(db, r->model, there, rest, deep + 1)) return false;
    LynVal *map = by_key(there, theirs, r->model), *pairs = between ? by_key(between, r->key, NULL) : NULL;
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        LynVal *row = lyn_arr_get(rows, i), *key = lyn_obj_get(row, mine), *got = lyn_arr();
        if (pairs) {
            LynVal *p = at_key(pairs, key), *once = lyn_p(lyn_obj());
            /* in the order of theirs, as one query would give them */
            for (size_t j = 0; j < lyn_arr_len(p); j++) { char *k = lyn_to_cstr_alloc(lyn_obj_get(lyn_arr_get(p, j), r->other)); lyn_obj_set(once, k, lyn_null()); free(k); }
            for (size_t j = 0; j < lyn_arr_len(there); j++) {
                char *k = lyn_to_cstr_alloc(lyn_obj_get(lyn_arr_get(there, j), theirs));
                if (lyn_obj_has(once, k)) { LynVal *shown = lyn_clone(lyn_arr_get(there, j)); hide(r->model, shown); lyn_arr_push(got, shown); }
                free(k);
            }
        } else {
            LynVal *list = at_key(map, key);
            if (list) { lyn_free(got); got = lyn_clone(list); }
        }
        if (r->kind == HAS_MANY || r->kind == MANY_TO_MANY) lyn_obj_set(row, r->name, got);
        else { LynVal *one = lyn_arr_get(got, 0); lyn_obj_set(row, r->name, one ? lyn_clone(one) : lyn_null()); lyn_free(got); }
    }
    return true;
}

/* with: "shop, reviews.author". Each name once, with all that goes on behind it */
static bool eager(LynDb *db, const LynModel *m, LynVal *rows, const char *with, int deep) {
    if (!with || !lyn_arr_len(rows)) return true;
    if (deep > MOST_DEEP) return false;
    LynVal *rest = lyn_p(lyn_obj());
    for (const char *p = with; *p;) {
        while (isspace((unsigned char)*p) || *p == ',') p++;
        size_t l = strcspn(p, ","), n = strcspn(p, ",. \t\n");
        if (!l) break;
        if (!relation(m, p, n)) {
            char *say = lyn_fmt("model of %s: it has no relation \"%.*s\"", m->table, (int)(n < 60 ? n : 60), p);
            lyn_app_mistake(db, say);
            if (!lyn_cur_rc()) free(say);
            return false;
        }
        char *name = lyn_strndup(p, n);
        LynBuf b;
        lynbuf_init(&b);
        const char *was = lyn_obj_get_str(rest, name, "");
        lynbuf_puts(&b, was);
        if (p[n] == '.') lynbuf_appendf(&b, "%s%.*s", *was ? "," : "", (int)(l - n - 1), p + n + 1);
        lyn_obj_set_str(rest, name, b.data ? b.data : "");
        lynbuf_free(&b);
        free(name);
        p += l;
    }
    for (size_t i = 0; i < rest->u.o.len; i++) {
        const char *name = rest->u.o.entries[i].key, *more = lyn_as_str(rest->u.o.entries[i].val, "");
        if (!load(db, m, rows, relation(m, name, strlen(name)), *more ? more : NULL, deep)) return false;
    }
    return true;
}

static LynVal *shown(LynQuery *q, const LynVal *raw, const char *with, bool all) {
    const LynModel *m = q ? (const LynModel *)lyn_q_model(q) : NULL;
    LynVal *rows = lyn_p(lyn_arr());
    if (!m) { if (q) { lyn_q_fail(q, LYN_SAY_MODEL_GET " needs a query of " LYN_SAY_MODEL_QUERY); q_get(q); } return rows; }
    for (size_t i = 0; i < lyn_arr_len(raw); i++) lyn_arr_push(rows, cast_row(m, lyn_arr_get(raw, i)));
    if (!eager(lyn_q_db(q), m, rows, with, 0)) return lyn_p(lyn_arr());
    for (size_t i = 0; i < lyn_arr_len(rows) && !all; i++) hide(m, lyn_arr_get(rows, i));
    return rows;
}

LynVal *model_get(LynQuery *q, const char *with) { return shown(q, q && lyn_q_model(q) ? q_get(q) : NULL, with, false); }
LynVal *lyn_model_rows(LynQuery *q, const char *with) { return shown(q, q && lyn_q_model(q) ? q_get(q) : NULL, with, true); }
bool lyn_model_eager(const LynModel *m, LynVal *rows, const char *with) { return eager(here(), m, rows, with, 0); }

LynVal *model_paginate(LynQuery *q, int64_t per_page, int64_t page, const char *with) {
    LynVal *p = q_paginate(q && lyn_q_model(q) ? q : NULL, per_page, page), *items = shown(q, lyn_obj_get(p, "items"), with, false);
    lyn_obj_set(p, "items", lyn_clone(items));
    return p;
}

/* ---------------- One row ---------------- */

static LynRecord *record(const LynModel *m, LynDb *db, const LynVal *row) {
    LynRecord *r = (LynRecord *)calloc(1, sizeof(LynRecord));
    lyn_pstr((char *)r);
    r->m = m;
    r->db = db;
    r->is = lyn_p(row ? cast_row(m, row) : lyn_obj());
    r->was = lyn_p(lyn_clone(r->is));
    r->there = row != NULL;
    return r;
}

LynRecord *lyn_record_of(const LynModel *m, const LynVal *is, const LynVal *was, bool there) {
    LynRecord *r = record(m, here(), NULL);
    r->is = lyn_p(is ? lyn_clone(is) : lyn_obj());
    r->was = lyn_p(was ? lyn_clone(was) : lyn_obj());
    r->there = there;
    return r;
}
LynVal *lyn_record_values(const LynRecord *r) { return r->is; }

LynRecord *model_first(LynQuery *q) {
    const LynModel *m = q ? (const LynModel *)lyn_q_model(q) : NULL;
    if (!m) { if (q) { lyn_q_fail(q, LYN_SAY_MODEL_FIRST " needs a query of " LYN_SAY_MODEL_QUERY); q_get(q); } return NULL; }
    LynVal *row = q_first(q);
    return row ? record(m, lyn_q_db(q), row) : NULL;
}

static LynRecord *find(const LynModel *m, LynDb *db, const LynVal *id, int trashed) {
    if (!id || id->type == LYN_NULL) return NULL;
    LynQuery *q = query(m, db, trashed);
    q_where(q, id_of(m), "=", id);
    return model_first(q);
}

LynRecord *model_find(const LynModel *m, const LynVal *id) { return find(m, here(), id, 0); }

LynRecord *model_find_or_fail(const LynModel *m, const LynVal *id) {
    LynRecord *r = model_find(m, id);
    if (!r && lyn_cur_rc() && !lyn_cur_rc()->err_status) lyn_throw(404, "Not found");
    return r;
}

LynRecord *model_new(const LynModel *m, const LynVal *values) {
    LynRecord *r = record(m, here(), NULL);
    record_fill(r, values);
    return r;
}

LynRecord *model_create(const LynModel *m, const LynVal *values) {
    LynRecord *r = model_new(m, values);
    return record_save(r) ? r : NULL;
}

static LynRecord *matching(const LynModel *m, const LynVal *match) {
    LynQuery *q = model_query(m);
    if (!match || match->type != LYN_OBJ || !match->u.o.len) { lyn_q_fail(q, "what has to match is " LYN_SAY_OBJECT " with columns"); q_get(q); return NULL; }
    for (size_t i = 0; i < match->u.o.len; i++) q_where(q, match->u.o.entries[i].key, "=", for_table(m, match->u.o.entries[i].key, match->u.o.entries[i].val));
    return model_first(q);
}

/* match is what the app wrote, so it is set whether it is fillable or not */
static LynRecord *made(const LynModel *m, const LynVal *match, const LynVal *values) {
    LynReqCtx *rc = lyn_cur_rc();
    if (rc && rc->err_status) return NULL;
    LynRecord *r = model_new(m, values);
    for (size_t i = 0; match && i < match->u.o.len; i++) record_set(r, match->u.o.entries[i].key, match->u.o.entries[i].val);
    if (record_save(r)) return r;
    return matching(m, match); /* another visitor was first */
}

LynRecord *model_first_or_create(const LynModel *m, const LynVal *match, const LynVal *values) {
    LynRecord *r = matching(m, match);
    return r ? r : made(m, match, values);
}

LynRecord *model_update_or_create(const LynModel *m, const LynVal *match, const LynVal *values) {
    LynRecord *r = matching(m, match);
    if (!r) { r = made(m, match, values); if (!r) return NULL; }
    record_fill(r, values);
    return record_save(r) ? r : NULL;
}

LynVal *record_get(const LynRecord *r, const char *column) { return r ? lyn_obj_get(r->is, column) : NULL; }
const char *record_str(const LynRecord *r, const char *column) { const LynVal *v = record_get(r, column); return !v || v->type == LYN_NULL ? "" : v->type == LYN_STR ? lyn_as_str(v, "") : lyn_pstr(lyn_to_cstr_alloc(v)); }
int64_t record_int(const LynRecord *r, const char *column) { return lyn_to_int(record_get(r, column)); }
double record_double(const LynRecord *r, const char *column) { return lyn_to_double(record_get(r, column)); }
bool record_bool(const LynRecord *r, const char *column) { const LynVal *v = record_get(r, column); return v && lyn_is_truthy(v); }
int64_t record_id(const LynRecord *r) { return r && r->there ? record_int(r, id_of(r->m)) : 0; }

void record_set(LynRecord *r, const char *column, const LynVal *value) { if (r && column) lyn_obj_set(r->is, column, cast(r->m, column, value)); }

void record_fill(LynRecord *r, const LynVal *values) {
    if (!r || !values || values->type != LYN_OBJ) return;
    for (size_t i = 0; i < values->u.o.len; i++) if (in_list(r->m->fillable, values->u.o.entries[i].key, NULL, 0)) record_set(r, values->u.o.entries[i].key, values->u.o.entries[i].val);
}

static bool changed(const LynRecord *r, const char *column) {
    const LynVal *a = lyn_obj_get(r->is, column), *b = lyn_obj_get(r->was, column);
    if (!lyn_obj_has(r->is, column)) return false;
    if (!lyn_obj_has(r->was, column)) return true;
    char *x = lyn_json_stringify(a), *y = lyn_json_stringify(b);
    bool same = strcmp(x, y) == 0;
    free(x); free(y);
    return !same;
}

bool record_dirty(const LynRecord *r, const char *column) {
    if (!r) return false;
    if (column) return changed(r, column);
    for (size_t i = 0; i < r->is->u.o.len; i++) if (changed(r, r->is->u.o.entries[i].key)) return true;
    return false;
}

LynVal *record_changes(const LynRecord *r) {
    LynVal *o = lyn_p(lyn_obj());
    for (size_t i = 0; r && i < r->is->u.o.len; i++) if (changed(r, r->is->u.o.entries[i].key)) lyn_obj_set(o, r->is->u.o.entries[i].key, lyn_clone(r->is->u.o.entries[i].val));
    return o;
}

LynVal *record_original(const LynRecord *r, const char *column) { return r ? lyn_obj_get(r->was, column) : NULL; }

/* The row of the table with the id it was read with */
static LynQuery *itself(const LynRecord *r) {
    LynQuery *q = query(r->m, r->db, 2);
    const LynVal *id = lyn_obj_get(r->was, id_of(r->m));
    if (!r->there || !id || id->type == LYN_NULL) lyn_q_fail(q, "this record isn't in the table");
    return q_where(q, id_of(r->m), "=", id);
}

bool record_save(LynRecord *r) {
    if (!r) return false;
    if (r->there && !record_dirty(r, NULL)) return true;
    if (r->m->timestamps) {
        LynVal *t = now();
        if (!r->there && !record_dirty(r, "created_at")) record_set(r, "created_at", t);
        if (!record_dirty(r, "updated_at")) record_set(r, "updated_at", t);
    }
    LynVal *set = record_changes(r), *row = lyn_p(lyn_obj());
    for (size_t i = 0; i < set->u.o.len; i++) lyn_obj_set(row, set->u.o.entries[i].key, for_table(r->m, set->u.o.entries[i].key, set->u.o.entries[i].val));
    if (r->there) { if (q_update(itself(r), row) != 1) return false; }
    else {
        LynQuery *q = query(r->m, r->db, 2);
        int64_t id = q_insert_id(q, row);
        if (id < 0) return false;
        if (!lyn_obj_has(r->is, id_of(r->m))) lyn_obj_set_int(r->is, id_of(r->m), id);
        r->there = true;
    }
    r->was = lyn_p(lyn_clone(r->is));
    return true;
}

bool record_update(LynRecord *r, const LynVal *values) { record_fill(r, values); return record_save(r); }

bool record_refresh(LynRecord *r) {
    LynVal *row = r && r->there ? q_first(itself(r)) : NULL;
    if (!row) return false;
    r->is = lyn_p(cast_row(r->m, row));
    r->was = lyn_p(lyn_clone(r->is));
    return true;
}

/* deleted_at alone: other changes stay unsaved */
static bool mark(LynRecord *r, LynVal *when) {
    LynVal *row = lyn_p(lyn_obj());
    lyn_obj_set(row, "deleted_at", lyn_clone(when));
    if (q_update(itself(r), row) != 1) return false;
    lyn_obj_set(r->is, "deleted_at", lyn_clone(when));
    lyn_obj_set(r->was, "deleted_at", lyn_clone(when));
    return true;
}

bool record_force_delete(LynRecord *r) {
    if (!r || !r->there) return false;
    LynQuery *q = itself(r);
    lyn_q_set_model(q, r->m, id_of(r->m), NULL, 2);
    if (q_delete(q) != 1) return false;
    r->there = false;
    return true;
}
bool record_delete(LynRecord *r) { return r && r->there && (r->m->soft_deletes ? mark(r, now()) : record_force_delete(r)); }
bool record_restore(LynRecord *r) { return r && r->there && r->m->soft_deletes && mark(r, lyn_p(lyn_null())); }
bool record_trashed(const LynRecord *r) { const LynVal *v = r && r->m->soft_deletes ? lyn_obj_get(r->is, "deleted_at") : NULL; return v && v->type != LYN_NULL; }

LynVal *record_val(const LynRecord *r, const char *with) {
    if (!r) return NULL;
    LynVal *rows = lyn_p(lyn_arr());
    lyn_arr_push(rows, lyn_clone(r->is));
    if (!eager(r->db, r->m, rows, with, 0)) return NULL;
    LynVal *row = lyn_arr_get(rows, 0);
    hide(r->m, row);
    return row;
}

/* ---------------- Relations of one row ---------------- */

static const LynRelation *its(const LynRecord *r, const char *name, LynRelationKind only, LynQuery *q) {
    const LynRelation *l = r && name ? relation(r->m, name, strlen(name)) : NULL;
    if (!l) lyn_q_fail(q, "it has no relation \"%.60s\"", name ? name : "");
    else if (!complete(l)) lyn_q_fail(q, "relation \"%.60s\" needs " LYN_SAY_RELATION_NEEDS, name);
    else if (only && l->kind != only) lyn_q_fail(q, "relation \"%.60s\" isn't a " LYN_SAY_MANY_TO_MANY, name);
    else if (!r->there) lyn_q_fail(q, "save the record before you ask for its relation \"%.60s\"", name);
    else return l;
    return NULL;
}

LynQuery *record_related(const LynRecord *r, const char *name) {
    if (!r) return NULL;
    LynQuery *bad = lyn_query(r->db, r->m->table);
    const LynRelation *l = its(r, name, (LynRelationKind)0, bad);
    if (!l) return bad;
    LynQuery *q = query(l->model, r->db, 0);
    const LynVal *id = lyn_obj_get(r->is, id_of(r->m));
    if (l->kind == BELONGS_TO) {
        const LynVal *to = lyn_obj_get(r->is, l->key);
        return to && to->type != LYN_NULL ? q_where(q, id_of(l->model), "=", to) : q_where_in(q, id_of(l->model), NULL);
    }
    if (l->kind != MANY_TO_MANY) return q_where(q, l->key, "=", id);
    return q_where_in(q, id_of(l->model), q_pluck(q_where(lyn_query(r->db, l->through), l->key, "=", id), l->other));
}

static LynVal *as_list(const LynVal *ids) {
    if (ids && ids->type == LYN_ARR) return (LynVal *)(uintptr_t)ids;
    LynVal *a = lyn_p(lyn_arr());
    if (ids && ids->type != LYN_NULL) lyn_arr_push(a, lyn_clone(ids));
    return a;
}

static bool attach(LynRecord *r, const LynRelation *l, const LynVal *ids) {
    const LynVal *id = lyn_obj_get(r->is, id_of(r->m));
    LynVal *there = q_pluck(q_where(lyn_query(r->db, l->through), l->key, "=", id), l->other), *seen = lyn_p(lyn_obj()), *fresh = lyn_p(lyn_arr()), *rows = lyn_p(lyn_arr()), *old = lyn_p(lyn_arr());
    for (size_t i = 0; i < lyn_arr_len(there); i++) add_unique(old, seen, lyn_arr_get(there, i));
    for (size_t i = 0; i < lyn_arr_len(ids); i++) add_unique(fresh, seen, lyn_arr_get(ids, i));
    for (size_t i = 0; i < lyn_arr_len(fresh); i++) {
        LynVal *row = lyn_obj();
        lyn_obj_set(row, l->key, lyn_clone(id));
        lyn_obj_set(row, l->other, lyn_clone(lyn_arr_get(fresh, i)));
        lyn_arr_push(rows, row);
    }
    return q_insert(lyn_query(r->db, l->through), rows) >= 0;
}

static const LynRelation *many(LynRecord *r, const char *name) {
    if (!r) return NULL;
    LynQuery *q = lyn_query(r->db, r->m->table);
    const LynRelation *l = its(r, name, MANY_TO_MANY, q);
    if (!l) q_get(q); /* says why */
    return l;
}

bool record_attach(LynRecord *r, const char *name, const LynVal *ids) { const LynRelation *l = many(r, name); return l && attach(r, l, as_list(ids)); }

bool record_detach(LynRecord *r, const char *name, const LynVal *ids) {
    const LynRelation *l = many(r, name);
    if (!l) return false;
    LynQuery *q = q_where(lyn_query(r->db, l->through), l->key, "=", lyn_obj_get(r->is, id_of(r->m)));
    if (ids) q_where_in(q, l->other, as_list(ids));
    return q_delete(q) >= 0;
}

bool record_sync(LynRecord *r, const char *name, const LynVal *ids) {
    const LynRelation *l = many(r, name);
    if (!l || !lyn_db_begin(r->db)) return false;
    LynVal *list = as_list(ids);
    LynQuery *q = q_where(lyn_query(r->db, l->through), l->key, "=", lyn_obj_get(r->is, id_of(r->m)));
    if (lyn_arr_len(list)) q_where_not_in(q, l->other, list);
    bool ok = q_delete(q) >= 0 && attach(r, l, list);
    if (!ok) { lyn_db_rollback(r->db); return false; }
    return lyn_db_commit(r->db);
}
