#ifndef LYN_CACHED_H
#define LYN_CACHED_H

/* Answers of the database that are kept for some seconds, when the app asks for it. One counts while its time isn't over and
 * nothing that this process has written since it was asked may have changed it. */

#include "lyn_db.h"

#ifdef __cplusplus
extern "C" {
#endif

/* As lyn_db_query and lyn_db_try. seconds 0, a statement that writes, one in a transaction, and one on a connection that this
 * request has changed (SET, a temporary table) always ask the database. */
LynVal *lyn_db_query_cached(LynDb *db, int seconds, const char *sql, const LynVal *params);
LynVal *lyn_db_try_cached(LynDb *db, int seconds, const char *sql, const LynVal *params);

/* For lyn_db.c, which holds db->mu: this ran, whether well or not. sql NULL: anything may be another now */
void    lyn_cached_note(LynDb *db, const char *sql);
/* What was open is rolled back */
void    lyn_cached_undo(LynDb *db);
void    lyn_cached_free(LynDb *db);
/* Of lyn_db.c: a kept answer was given, for the profiler and for pages that follow its tables */
void    lyn_db_told(LynDb *db, const char *sql, const LynVal *params, const LynVal *rows);
/* Has this request changed something about the connection? */
bool    lyn_db_changed_connection(const LynDb *db);

#ifdef __cplusplus
}
#endif

#endif
