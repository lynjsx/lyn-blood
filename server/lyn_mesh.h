#ifndef LYN_MESH_H
#define LYN_MESH_H

/* One app in several processes (docs/microservices.md): the functions with @Service("billing") run in the process with
 * LYN_SERVICE=billing, and the one that visitors reach sends their calls there, as LYN_SPLIT_SERVICES says.
 * Each call has a signed token that works once, for 60 seconds, for this body and this service. It is the token of the other
 * ports of Lyn too. */

#include "lyn_eval.h"
#include "lyn_http.h"

/* When the app starts: reads the settings, and says in the log what is wrong with them */
void    lyn_mesh_start(LynApp *app);
void    lyn_mesh_free(LynApp *app);
bool    lyn_mesh_is_worker(const LynApp *app);
/* Is this function of another process? Then forward() has its answer */
bool    lyn_mesh_is_elsewhere(const LynApp *app, const LynVal *annotations);
LynVal *lyn_mesh_forward(LynReqCtx *rc, const char *function, const LynVal *annotations, const LynVal *args, int *status, char *err, size_t cap);
/* In a worker: may it run this function? */
bool    lyn_mesh_is_mine(const LynApp *app, const LynVal *annotations);
/* In a worker: the answer to /_lyn/rpc */
void    lyn_mesh_answer(LynReqCtx *rc, LynHttpResponse *resp);

/* For Studio: {self, services: [{name, url, prefixes, timeoutSeconds, retries, signed}]}; prefixes: its functions */
LynVal *lyn_mesh_list(const LynApp *app);

/* A token for a call of audience with this body; free it. NULL: no key */
char   *lyn_mesh_token(const LynApp *app, const char *audience, const char *body, size_t len, const LynVal *user, const char *ip);
/* What a token says, when it is for this process and this body, and hasn't been used; else NULL with status and err */
LynVal *lyn_mesh_check(LynApp *app, const char *token, const char *body, size_t len, int *status, char *err, size_t cap);

/* lync serve --split: starts a worker for each service of the app in dir (replicas of each), sets the environment for the server of this
 * process, and leaves the workers to end with it */
bool    lyn_mesh_split(const char *program, const char *dir, int port, int replicas);
/* lync split:plan: how to start each process */
void    lyn_mesh_plan(const LynApp *app, int port, int replicas);
/* In a worker of --split: ends it when the server that started it is gone */
void    lyn_mesh_follow(void);

#endif
