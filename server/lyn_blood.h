#ifndef LYN_BLOOD_H
#define LYN_BLOOD_H

/* Between Lyn's server, which is C, and an app, which is a library made of Blood. Calls into the app go through the
 * lyn_app_run_* functions: a failed bounds check, an overflow, an endless loop or a stack
 * that is full ends that one request, not the server. What the app calls goes through one table (sdk/bridge.c). */

#include "lyn_eval.h"
#include "lyn_runtime.h"
#include <signal.h>

#ifdef __cplusplus
extern "C" {
#endif

char   *lyn_app_run_comp(LynReqCtx *rc, LynCompFn fn, const LynVal *props, const char *children);
LynVal *lyn_app_run_rpc(LynReqCtx *rc, LynRpcFn fn, const LynVal *args);
LynVal *lyn_app_run_endpoint(LynReqCtx *rc, LynEndpointFn fn);
LynVal *lyn_app_run_job(LynReqCtx *rc, LynJobFn fn, const LynVal *payload, int64_t id, const char *lease);
void    lyn_app_run_init(LynApp *app, LynInitFn fn);
void    lyn_app_run_back(void (*fn)(void *arg), void *arg, const void *code);

/* In a signal handler. true: the thread goes on in the app, which ends this call as a trap does; false: this signal isn't about the app's code */
bool lyn_guard_signal(int sig, siginfo_t *info, void *context);

/* The library of the app was just loaded: its components and functions get into the tables */
bool   lyn_blood_register(LynApp *app, char *why, size_t cap);

/* The compiler, in Blood (compiler/) */
bool   lyn_blood_build(LynApp *app, size_t n, char *hash17, char *lib, size_t cap, size_t *made, LynVal *errors);
/* lynb test: builds the app with its tests and runs them; only: a part of the name of a test */
int    lyn_blood_test(const char *dir, const char *only);
/* A place in the Blood that was made of a source file -> the place in that file. file: at least 4096 bytes */
bool   lyn_blood_place(const char *made_file, int line, int column, char *file, size_t cap, int *line_out);

#ifdef __cplusplus
}
#endif

#endif
