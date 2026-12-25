#ifndef LYN_TX_H
#define LYN_TX_H

/* Transactions within transactions, and what happens once the outermost has committed (docs/database.md) */

#include "lyn_db.h"

#ifdef __cplusplus
extern "C" {
#endif

/* lyn_db_begin, lyn_db_commit and lyn_db_rollback (lyn_db.h) are here, too: inside of a transaction they set, let go and
 * go back to a savepoint. How many are open, 0 outside: */
int  lyn_db_level(LynDb *db);
/* Runs fn(arg) when the outermost transaction has committed, at once outside of one. drop(arg) is called afterwards, and
 * also when a rollback means that fn never runs (either may be NULL). */
typedef void (*LynAfterFn)(void *arg);
void lyn_db_after(LynDb *db, LynAfterFn fn, void *arg, LynAfterFn drop);
/* The end of a request: what waits is dropped; the transaction itself lyn_db_end_request rolls back */
void lyn_tx_forget(LynDb *db);

/* For apps, on the app's database */
bool db_transaction(bool (*work)(void *arg), void *arg);     /* commits when work gives true and nothing was thrown */
void db_after_commit(void (*fn)(const LynVal *data), const LynVal *data);
int  db_level(void);

#ifdef __cplusplus
}
#endif

#endif
