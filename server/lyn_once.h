#ifndef LYN_ONCE_H
#define LYN_ONCE_H

/* A scheduled task runs once in a minute, and never beside itself, although several processes or servers with one database
 * run the schedule (table lyn_schedule) */

#include "lyn_db.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { LYN_ONCE_LEASE = 3600 }; /* seconds after which a run of another machine that never ended doesn't count any more */

/* May this process run the task for this minute? Only one that asks hears true. A database that can't be asked is no reason
 * not to run it: true, and *held is false */
bool lyn_once_claim(LynDb *db, const char *task, int64_t now, bool *held);
/* The run has ended: the next one may begin */
void lyn_once_release(LynDb *db, const char *task);

#ifdef __cplusplus
}
#endif

#endif
