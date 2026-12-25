#ifndef LYN_CONTEXT_H
#define LYN_CONTEXT_H

/* What the server says a context begins with, on every page, and who may have it (docs/context.md#from-the-server).
 * Said while the app starts it is for all visitors, said during a request for this one, and that goes first. */

#include "lyn_eval.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- For the app ---------------- */

bool    context_share(const char *name, const LynVal *value);                       /* what context(name, ...) begins with, for everybody */
bool    context_share_with(const char *name, const LynVal *value, const char *who); /* "auth", "role:staff", a permission, or "server" for no browser */
LynVal *context_shared(const char *name);                                           /* on the server, whoever asks; NULL when there is none */

/* ---------------- For the server ---------------- */

/* who: "public", "auth", "role:staff", a permission, or "server" for no browser at all. False when it is none of these */
bool          lyn_context_share(LynReqCtx *rc, const char *key, const LynVal *val, const char *who);
/* The value whoever asks, for code of the server; NULL when there is none. who may be NULL */
const LynVal *lyn_context_shared(const LynReqCtx *rc, const char *key, const char **who);
bool          lyn_context_may(LynReqCtx *rc, const char *who);
/* What a component's context begins with for this visitor (free it), or NULL: the component's own value. Columns that hold secrets
 * aren't in it. *closed: it is for the server only, so a component that asks for it is a mistake */
LynVal       *lyn_context_first(LynReqCtx *rc, const char *key, bool *closed);

#ifdef __cplusplus
}
#endif

#endif
