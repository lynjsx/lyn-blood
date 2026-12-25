#ifndef LYN_MODEL_H
#define LYN_MODEL_H

/* Tables as models (docs/database.md).
 *
 *     // app/models/tea.h
 *     extern const LynModel Tea;
 *
 *     // app/models/tea.c
 *     static const LynRelation TEA[] = {{"shop", BELONGS_TO, &Shop, .key = "shop_id"}, {"reviews", HAS_MANY, &Review, .key = "tea_id"}, {0}};
 *     const LynModel Tea = {.table = "teas", .fillable = "name, price", .casts = "open: bool", .timestamps = true, .relations = TEA};
 *
 *     LynRecord *t = model_create(&Tea, input);     // only name and price are taken from input
 *     record_set(t, "price", 420);
 *     record_save(t);                               // writes the price alone
 *     LynVal *teas = model_get(q_where(model_query(&Tea), "price", "<", 500), "shop, reviews"); */

#include "lyn_query.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LynModel LynModel;
typedef enum { HAS_MANY = 1, HAS_ONE, BELONGS_TO, MANY_TO_MANY } LynRelationKind;

typedef struct {
    const char      *name;       /* "reviews" */
    LynRelationKind  kind;
    const LynModel  *model;      /* whose rows */
    const char      *key;        /* BELONGS_TO: the column here with their id. Else the column there (or in through) with our id */
    const char      *through;    /* MANY_TO_MANY: the table between, "tag_tea" */
    const char      *other;      /* and its column with their id, "tag_id" */
} LynRelation;

struct LynModel {
    const char *table;
    const char *id;              /* the column; NULL: "id" */
    const char *fillable;        /* "name, price": what model_create and record_fill take. NULL: nothing */
    const char *hidden;          /* "password": never in model_get and record_val */
    const char *casts;           /* "open: bool, price: int, cost: float, tags: json" */
    bool        timestamps;      /* created_at and updated_at are kept */
    bool        soft_deletes;    /* deleted_at: a deleted row stays, and is left out */
    const LynRelation *relations; /* the last one is {0} */
};

typedef struct LynRecord LynRecord; /* one row; it lives as long as the request */

/* Queries: every q_ function goes on from here. Of a model with soft_deletes, q_delete marks the rows as deleted */
LynQuery  *model_query(const LynModel *m);
LynQuery  *model_with_trashed(const LynModel *m);                /* the deleted ones too */
LynQuery  *model_only_trashed(const LynModel *m);
LynVal    *model_get(LynQuery *q, const char *with);             /* rows as objects, with "shop, reviews.author" in them; with may be NULL */
LynVal    *model_paginate(LynQuery *q, int64_t per_page, int64_t page, const char *with);
LynRecord *model_first(LynQuery *q);                             /* or NULL */

LynRecord *model_find(const LynModel *m, const LynVal *id);      /* or NULL */
LynRecord *model_find_or_fail(const LynModel *m, const LynVal *id); /* else the visitor gets a 404 */
LynRecord *model_new(const LynModel *m, const LynVal *values);   /* not saved yet */
LynRecord *model_create(const LynModel *m, const LynVal *values); /* NULL: it failed */
LynRecord *model_first_or_create(const LynModel *m, const LynVal *match, const LynVal *values);
LynRecord *model_update_or_create(const LynModel *m, const LynVal *match, const LynVal *values);

LynVal     *record_get(const LynRecord *r, const char *column);  /* or NULL */
const char *record_str(const LynRecord *r, const char *column);  /* "" when there is none */
int64_t     record_int(const LynRecord *r, const char *column);
double      record_double(const LynRecord *r, const char *column);
bool        record_bool(const LynRecord *r, const char *column);
int64_t     record_id(const LynRecord *r);                       /* 0: not saved yet */
void        record_set(LynRecord *r, const char *column, const LynVal *value); /* any column: for values of your own */
void        record_fill(LynRecord *r, const LynVal *values);     /* the fillable ones; the rest is left out */
bool        record_dirty(const LynRecord *r, const char *column); /* column NULL: any */
LynVal     *record_changes(const LynRecord *r);                  /* {column: new value} */
LynVal     *record_original(const LynRecord *r, const char *column);
bool        record_save(LynRecord *r);                           /* the changed columns; nothing changed: no statement */
bool        record_update(LynRecord *r, const LynVal *values);   /* record_fill and record_save */
bool        record_refresh(LynRecord *r);                        /* reads it again */
bool        record_delete(LynRecord *r);
bool        record_restore(LynRecord *r);
bool        record_force_delete(LynRecord *r);                   /* also with soft_deletes */
bool        record_trashed(const LynRecord *r);
LynVal     *record_val(const LynRecord *r, const char *with);    /* as an object without the hidden columns, for a page or an answer */
LynQuery   *record_related(const LynRecord *r, const char *relation); /* its rows of that relation, to go on with q_ */
/* MANY_TO_MANY: ids is one id or a list of them */
bool        record_attach(LynRecord *r, const char *relation, const LynVal *ids); /* those that aren't there yet */
bool        record_detach(LynRecord *r, const char *relation, const LynVal *ids); /* NULL: all */
bool        record_sync(LynRecord *r, const char *relation, const LynVal *ids);   /* exactly these */

/* For a language with records of its own (structs of C++, for one) */
LynVal     *lyn_model_rows(LynQuery *q, const char *with);       /* as model_get, with the hidden columns of the model itself in them */
LynRecord  *lyn_record_of(const LynModel *m, const LynVal *is, const LynVal *was, bool there); /* is: its values now; was: those of the table */
LynVal     *lyn_record_values(const LynRecord *r);               /* all of them */
bool        lyn_model_eager(const LynModel *m, LynVal *rows, const char *with); /* puts the relations into rows that were read already */

#ifdef __cplusplus
}
#endif

#ifndef __cplusplus
#define model_find(m, id)            model_find(m, LYN_BIND(id))
#define model_find_or_fail(m, id)    model_find_or_fail(m, LYN_BIND(id))
#define record_set(r, column, value) record_set(r, column, LYN_BIND(value))
#define record_attach(r, relation, ids) record_attach(r, relation, LYN_BIND(ids))
#define record_detach(r, relation, ids) record_detach(r, relation, LYN_BIND(ids))
#define record_sync(r, relation, ids)   record_sync(r, relation, LYN_BIND(ids))
#endif

#endif
