#ifndef LYN_STOP_H
#define LYN_STOP_H

/* A process that is told to stop finishes what it is at. A job or a request that never ends must not keep it: after a time it
 * ends anyway, and the job goes back into the queue. */

#include "lyn_eval.h"
#include <signal.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Which job runs now, for when this process has to end before it; id 0: none any more, -1: a scheduled task */
void lyn_stop_job(int64_t id, const char *lease, const char *what);
/* From now on: once *stop is set, a request has LYN_STOP_REQUEST seconds and a job LYN_STOP_SECONDS of .env (60). What still runs
 * then is said, and the process ends with *code. Once in a process. */
#define LYN_STOP_REQUEST 15
void lyn_stop_watch(LynApp *app, const volatile sig_atomic_t *stop, const volatile sig_atomic_t *code);

#ifdef __cplusplus
}
#endif

#endif
