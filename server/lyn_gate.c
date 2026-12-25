/* Gates: a permission that a function of the app answers */
#include "lyn_gate.h"
#include "lyn_runtime.h"
#include "lyn_names.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *ability; LynGate fn; LynGateWith call; void *with; void (*drop)(void *with); } Gate;
struct LynGates { Gate *g; size_t n; };

static _Thread_local int deep; /* a gate that asks for itself would never end */

static void let_go(Gate *g) { if (g->drop) g->drop(g->with); free(g->ability); }

static void add(const char *ability, Gate is) {
    LynReqCtx *rc = lyn_cur_rc();
    LynApp *app = rc ? rc->app : NULL;
    bool names = ability && *ability && !strpbrk(ability, "|* ");
    if (!app || !app->starting || !names || (!is.fn && !is.call)) {
        char why[200];
        snprintf(why, sizeof(why), "The gate \"%.80s\" %s", ability ? ability : "", !names ? "needs the name of one permission, such as notes.edit" : !is.fn && !is.call ? "has no function" : "belongs into an " LYN_SAY_INIT " function");
        if (rc) (lyn_throw)(500, why); else fprintf(stderr, "[lyn] %s\n", why);
        if (is.drop) is.drop(is.with);
        return;
    }
    is.ability = lyn_strdup(ability);
    if (!app->gates) app->gates = (struct LynGates *)calloc(1, sizeof(struct LynGates));
    struct LynGates *l = app->gates;
    for (size_t i = 0; i < l->n; i++) if (strcmp(l->g[i].ability, ability) == 0) { let_go(&l->g[i]); l->g[i] = is; return; } /* the last one wins */
    l->g = (Gate *)realloc(l->g, (l->n + 1) * sizeof(Gate));
    l->g[l->n++] = is;
}

void auth_gate(const char *ability, LynGate fn) { add(ability, (Gate){.fn = fn}); }
void lyn_gate_add(const char *ability, LynGateWith call, void *with, void (*drop)(void *with)) { add(ability, (Gate){.call = call, .with = with, .drop = drop}); }

int lyn_gate_ask(LynReqCtx *rc, const char *ability, const LynVal *about) {
    const struct LynGates *l = rc && rc->app ? rc->app->gates : NULL;
    for (size_t i = 0; l && i < l->n; i++) {
        const Gate *g = &l->g[i];
        if (strcmp(g->ability, ability) != 0) continue;
        if (!rc->user) return 0;
        if (deep >= 16) {
            char why[200];
            snprintf(why, sizeof(why), "The gate \"%.80s\" asks for itself", ability);
            (lyn_throw)(500, why);
            return 0;
        }
        LynReqCtx *before = lyn_cur_rc(); /* (guards are asked before a request is the present one) */
        lyn_set_cur_rc(rc);
        deep++;
        bool ok = g->fn ? g->fn(rc->user, about) : g->call(rc->user, about, g->with);
        deep--;
        lyn_set_cur_rc(before);
        return ok && !rc->err_status; /* one that failed has not said yes */
    }
    return -1;
}

bool auth_can(const char *ability, const LynVal *about) {
    LynReqCtx *rc = lyn_cur_rc();
    if (!rc || !ability) return false;
    return about ? lyn_gate_ask(rc, ability, about) == 1 : lyn_req_can(rc, ability);
}

void lyn_gate_free(LynApp *app) {
    struct LynGates *l = app ? app->gates : NULL;
    if (!l) return;
    for (size_t i = 0; i < l->n; i++) let_go(&l->g[i]);
    free(l->g);
    free(l);
    app->gates = NULL;
}
