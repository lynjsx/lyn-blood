#ifndef LYN_READY_H
#define LYN_READY_H

/* One connection for all requests of a process, one after another. For SQLite: the statements that were used last stay
 * prepared, and what a request changed about the connection is undone before the next one. A server's connection does the same
 * in lyn_remote.c. Only for lyn_db.c, which holds db->mu. */

#include <sqlite3.h>
#include "lyn_db.h"

#ifdef __cplusplus
extern "C" {
#endif

/* As sqlite3_prepare_v2. rest: what stands behind the statement ("" when nothing does). */
int  lyn_ready_take(LynDb *db, const char *sql, sqlite3_stmt **stmt, const char **rest);
/* It is done: kept for the next time, or let go when it failed */
void lyn_ready_give(LynDb *db, sqlite3_stmt *stmt, bool failed);
/* A value that goes with a statement that is kept, for whoever took it (NULL inside: nobody has set it). NULL: it isn't kept */
LynVal **lyn_ready_with(LynDb *db, const sqlite3_stmt *stmt);
/* All of them go */
void lyn_ready_drop(LynDb *db);
void lyn_ready_free(LynDb *db);
/* How the connection is now is how each request finds it */
void lyn_ready_look(LynDb *db);
/* This statement was run: does something of it stay? */
void lyn_ready_note(LynDb *db, const char *sql);
bool lyn_ready_stays(const LynDb *db);
/* true: there may have been something */
bool lyn_ready_clean(LynDb *db);

#ifdef __cplusplus
}
#endif

#endif
