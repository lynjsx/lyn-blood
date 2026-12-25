#ifndef LYN_SCHEMA_H
#define LYN_SCHEMA_H

/* Tables without writing SQL, for migrations in C (docs/database.md). The same lines make the table in SQLite, PostgreSQL
 * and MySQL.
 *
 *     // database/migrations/0002_teas.c
 *     #include "lyn.h"
 *
 *     MIGRATE_UP {
 *         LynTable *t = schema_create("teas");
 *         t_id(t);
 *         t_string(t, "name", 80);
 *         t_integer(t, "price"); t_default(t, 0);
 *         t_text(t, "note");     t_nullable(t);
 *         t_timestamps(t);
 *         t_index(t, "name");
 *         schema_save(t);
 *     }
 *     MIGRATE_DOWN { schema_drop("teas"); }
 */

#include "lyn_query.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LynTable LynTable;

LynTable *schema_create(const char *table);                      /* a new one */
LynTable *schema_table(const char *table);                       /* one that is there: what follows is added to it */
bool      schema_save(LynTable *t);                              /* does it; false: it failed, and so does the migration */
bool      schema_drop(const char *table);                        /* when it is there */
bool      schema_rename(const char *from, const char *to);
bool      schema_has_table(const char *table);
bool      schema_has_column(const char *table, const char *column);

/* Columns: NOT NULL unless t_nullable follows */
void t_id(LynTable *t);                                          /* id: the number of a row */
void t_string(LynTable *t, const char *name, int most);          /* most: characters; 0: 255 */
void t_text(LynTable *t, const char *name);
void t_integer(LynTable *t, const char *name);
void t_big_integer(LynTable *t, const char *name);               /* 64 bits: also for the id of another table */
void t_float(LynTable *t, const char *name);
void t_decimal(LynTable *t, const char *name, int digits, int after); /* 10, 2: 12345678.90 */
void t_boolean(LynTable *t, const char *name);
void t_date(LynTable *t, const char *name);
void t_timestamp(LynTable *t, const char *name);
void t_json(LynTable *t, const char *name);
void t_timestamps(LynTable *t);                                  /* created_at, updated_at */
void t_soft_deletes(LynTable *t);                                /* deleted_at */
/* For the column before them */
void t_nullable(LynTable *t);
void t_unique(LynTable *t);
void t_default(LynTable *t, const LynVal *value);
void t_default_now(LynTable *t);
/* For the table */
void t_index(LynTable *t, const char *columns);                  /* "user_id, name" */
void t_unique_index(LynTable *t, const char *columns);
void t_foreign(LynTable *t, const char *column, const char *table, const char *id, const char *on_delete); /* "cascade", "set null", "restrict" */
/* After schema_table */
void t_drop_column(LynTable *t, const char *name);
void t_rename_column(LynTable *t, const char *from, const char *to);
void t_drop_index(LynTable *t, const char *columns);             /* that of t_index or t_unique_index with the same columns */
void t_if_not_exists(LynTable *t);                               /* after schema_create: nothing is done when the table is there */

LynTable *lyn_schema(LynDb *db, const char *table, bool create); /* for another database than the app's */
LynVal   *lyn_schema_sql(LynTable *t);                           /* the statements, as schema_save runs them */

/* A migration in C: each file has these two once */
#define MIGRATE_UP   LYN_MIGRATE_(up, false)
#define MIGRATE_DOWN LYN_MIGRATE_(down, true)
#define LYN_MIGRATE_(way, back) static void lyn_migrates_##way(void); \
    __attribute__((constructor)) static void lyn_adds_##way(void) { lyn_migration_add(__FILE__, lyn_migrates_##way, back); } \
    static void lyn_migrates_##way(void)
void lyn_migration_add(const char *file, void (*fn)(void), bool back);
void lyn_migration_add_with(const char *file, void (*fn)(void *with), void *with, bool back); /* for a language whose functions carry something */
/* Runs that of database/migrations/<name>; false with why */
bool lyn_migration_run(LynDb *db, const char *name, bool back, char *why, size_t cap);

#ifdef __cplusplus
}
#endif

#ifndef __cplusplus
#define t_default(t, value) t_default(t, LYN_BIND(value))
#endif

#endif
