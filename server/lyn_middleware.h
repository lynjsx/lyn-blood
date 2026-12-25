#ifndef LYN_MIDDLEWARE_H
#define LYN_MIDDLEWARE_H

/* Middleware: code of the app around its answers (docs/middleware.md).
 * The server calls lyn_mw_run once around a request and once around each page, endpoint and server function that has
 * @Middleware("name"). A middleware calls lyn_next(next) to go on; one that doesn't has refused. */

#include <stddef.h>
#include "lyn_eval.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LynNext LynNext;
typedef void (*LynMiddleware)(LynNext *next);

/* For @Init or app/boot.c */
void app_use(LynMiddleware fn);                              /* around every request */
void app_use_path(const char *path, LynMiddleware fn);       /* "/admin": this address and all below it */
void app_middleware(const char *name, LynMiddleware fn);     /* a name for @Middleware("name") */

/* For a language whose functions carry something with them: call(next, with), and drop(with) at the end. name or path as above, or
 * neither: around every request. label: what Studio shows, such as where it stands */
typedef void (*LynMiddlewareWith)(LynNext *next, void *with);
void lyn_mw_add(const char *name, const char *path, const char *label, LynMiddlewareWith call, void *with, void (*drop)(void *with));

/* Inside of one */
void        lyn_next(LynNext *next);                         /* what is further in: other middleware, then the page */
int         res_status(void);                                /* of the answer, after lyn_next */
const char *res_header(const char *name);                    /* "" when it has none */
void        res_set_header(const char *name, const char *value);
const char *res_body(size_t *len);                           /* len may be NULL */

/* A value for what is further in: it stays on the server, until the request is answered */
void        req_set(const char *name, const LynVal *value);
LynVal     *req_get(const char *name);                       /* NULL when nobody set it */

struct LynHttpResponse; /* lyn_http.h */
/* For the server. What is innermost: it fills resp */
typedef void (*LynMwLast)(LynReqCtx *rc, struct LynHttpResponse *resp, void *arg);
/* names NULL: those of app_use and app_use_path. Else the list of @Middleware. false: a middleware refused, and resp has the
 * answer; *status and err say what (both may be NULL) */
bool lyn_mw_run(LynReqCtx *rc, struct LynHttpResponse *resp, const LynVal *names, LynMwLast last, void *arg, int *status, char *err, size_t cap);
void lyn_mw_free(LynApp *app);
/* For Studio. Those around every request as text, in their order; named: the names of app_middleware instead */
LynVal *lyn_mw_list(const LynApp *app, bool named);

#ifdef __cplusplus
}
#endif

#endif
