#ifndef LYN_GATE_H
#define LYN_GATE_H

/* Gates: permissions that a function of the app answers, for "their own notes" and other things that a role can't say
 * (docs/auth.md#who-may-change-this-one). A gate has the name of a permission and goes before what the roles have. */

#include "lyn_eval.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*LynGate)(const LynVal *user, const LynVal *about);

/* In an @Init function. user: who asks, never NULL; about: what auth_can was given, NULL when nothing was */
void auth_gate(const char *ability, LynGate fn);
/* May the visitor do this with this one? Without a gate of this name nobody may. A guest never may. about NULL: like is_allowed */
bool auth_can(const char *ability, const LynVal *about);

/* For a language whose functions carry something with them; drop(with) at the end */
typedef bool (*LynGateWith)(const LynVal *user, const LynVal *about, void *with);
void lyn_gate_add(const char *ability, LynGateWith call, void *with, void (*drop)(void *with));

/* For the server. 1 or 0; -1: there is no gate of this name. user: rc's own */
int  lyn_gate_ask(LynReqCtx *rc, const char *ability, const LynVal *about);
void lyn_gate_free(LynApp *app);

#ifdef __cplusplus
}
#endif

#endif
