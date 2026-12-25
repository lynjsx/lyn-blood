#ifndef LYN_QUERY_H
#define LYN_QUERY_H

/* Queries without writing SQL (docs/database.md). Names are checked and quoted, values are bound.
 *
 *     LynQuery *q = db_table("teas");
 *     q_where(q, "price", "<", 500);
 *     q_order_by(q, "name", "asc");
 *     LynVal *page = q_paginate(q, 20, 1);
 *
 * Each q_ function that adds something gives q again. A mistake (a wrong operator, a name with a quote in it) stops the
 * query: nothing is run, the terminal says why, and the visitor gets a 500. */

#include "lyn_val.h"
#include "lyn_db.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LynQuery LynQuery;

LynQuery *db_table(const char *table);
LynQuery *lyn_query(LynDb *db, const char *table);

LynQuery *q_select(LynQuery *q, const char *columns);            /* "id, name, users.email AS mail, count(*) AS n" */
LynQuery *q_distinct(LynQuery *q);
LynQuery *q_where(LynQuery *q, const char *column, const char *op, const LynVal *value);  /* = != < <= > >= like "not like"; NULL: IS NULL */
LynQuery *q_or_where(LynQuery *q, const char *column, const char *op, const LynVal *value);
LynQuery *q_where_in(LynQuery *q, const char *column, const LynVal *values);              /* an empty list matches nothing */
LynQuery *q_where_not_in(LynQuery *q, const char *column, const LynVal *values);
LynQuery *q_where_null(LynQuery *q, const char *column);
LynQuery *q_where_not_null(LynQuery *q, const char *column);
LynQuery *q_open(LynQuery *q);                                   /* ( ... ) around the conditions up to q_close */
LynQuery *q_or_open(LynQuery *q);
LynQuery *q_close(LynQuery *q);
LynQuery *q_join(LynQuery *q, const char *table, const char *first, const char *op, const char *second);
LynQuery *q_left_join(LynQuery *q, const char *table, const char *first, const char *op, const char *second);
LynQuery *q_group_by(LynQuery *q, const char *columns);
LynQuery *q_order_by(LynQuery *q, const char *column, const char *direction);             /* "asc", "desc" */
LynQuery *q_limit(LynQuery *q, int64_t n);
LynQuery *q_offset(LynQuery *q, int64_t n);
LynQuery *q_lock_for_update(LynQuery *q);                        /* in a transaction: others wait for these rows */
LynQuery *q_shared_lock(LynQuery *q);
LynQuery *q_cached(LynQuery *q, int seconds);                    /* what it reads is kept so long, or until this process writes to its tables */

/* Reading */
LynVal *q_get(LynQuery *q);                                      /* a list of rows */
LynVal *q_first(LynQuery *q);                                    /* or NULL */
LynVal *q_find(LynQuery *q, const LynVal *id);                   /* the row with this id, or NULL */
LynVal *q_value(LynQuery *q, const char *column);                /* of the first row, or NULL */
LynVal *q_pluck(LynQuery *q, const char *column);                /* a list of this column */
LynVal *q_pluck_by(LynQuery *q, const char *column, const char *key);  /* {key: column} */
int64_t q_count(LynQuery *q);                                    /* -1: it failed, as with all numbers below */
bool    q_exists(LynQuery *q);
LynVal *q_paginate(LynQuery *q, int64_t per_page, int64_t page); /* {items, total, page, perPage, lastPage, hasMore} */

/* Writing. update, increment, decrement and delete change every row that the conditions match */
int64_t q_insert(LynQuery *q, const LynVal *row_or_rows);        /* how many rows */
int64_t q_insert_id(LynQuery *q, const LynVal *row);             /* its id */
int64_t q_update(LynQuery *q, const LynVal *values);
int64_t q_increment(LynQuery *q, const char *column, double by);
int64_t q_decrement(LynQuery *q, const char *column, double by);
int64_t q_delete(LynQuery *q);
int64_t q_upsert(LynQuery *q, const LynVal *rows, const char *unique_by, const char *update);  /* update NULL: all the others */

LynVal *q_sql(LynQuery *q);                                      /* {sql, bindings} of what q_get would run */
const char *q_error(LynQuery *q);                                /* why it can't run, or "" */

/* For models (lyn_model.c) */
LynQuery *lyn_q_together(LynQuery *q);                           /* brackets around all conditions so far */
LynDb    *lyn_q_db(LynQuery *q);
/* id: what q_find looks at. soft: the column that marks a deleted row, or NULL. trashed: 0 without those, 1 only those, 2 all */
void      lyn_q_set_model(LynQuery *q, const void *model, const char *id, const char *soft, int trashed);
const void *lyn_q_model(const LynQuery *q);
void      lyn_q_fail(LynQuery *q, const char *fmt, ...);
bool      lyn_q_plain(LynQuery *q, const char *what);            /* false (and it fails) when q has a limit, join ... that what would leave out */
int       lyn_q_open_groups(const LynQuery *q);
/* A mistake of the app itself: the terminal says it, and the developer; a visitor of a live site reads "Server error" */
void      lyn_app_mistake(LynDb *db, const char *text);
/* A language with exceptions deals with it itself: called instead when it is set */
extern void (*lyn_on_mistake)(LynDb *db, const char *text);
/* A name as this database takes it, quoted; NULL when it can't be one (free it) */
char     *lyn_db_ident(const LynDb *db, const char *name);

/* A value of C as a LynVal, for the macros below */
LynVal *lyn_bind_int(long long n);
LynVal *lyn_bind_double(double d);
LynVal *lyn_bind_bool(bool b);
LynVal *lyn_bind_str(const char *s);
LynVal *lyn_bind_val(const void *v);

#ifdef __cplusplus
}
#endif

#ifndef __cplusplus
/* Any value: 5, 1.5, true, "text", a LynVal * or NULL */
#define LYN_BIND(x) _Generic((x), _Bool: lyn_bind_bool, char: lyn_bind_int, signed char: lyn_bind_int, unsigned char: lyn_bind_int, short: lyn_bind_int, unsigned short: lyn_bind_int, \
    int: lyn_bind_int, unsigned: lyn_bind_int, long: lyn_bind_int, unsigned long: lyn_bind_int, long long: lyn_bind_int, unsigned long long: lyn_bind_int, \
    float: lyn_bind_double, double: lyn_bind_double, char *: lyn_bind_str, const char *: lyn_bind_str, default: lyn_bind_val)(x)
#define q_where(q, column, op, value)    q_where(q, column, op, LYN_BIND(value))
#define q_or_where(q, column, op, value) q_or_where(q, column, op, LYN_BIND(value))
#define q_find(q, id)                    q_find(q, LYN_BIND(id))
#endif

#endif
