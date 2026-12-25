#include "lyn_context.h"
#include "lyn_runtime.h"

#include <string.h>

bool lyn_context_share(LynReqCtx *rc, const char *key, const LynVal *val, const char *who) {
    static const char *const WRONG[] = {"", "owner", "role:", "guest", NULL};
    if (!rc || !rc->app || !key || !*key || !who) return false;
    for (int i = 0; WRONG[i]; i++) if (strcmp(who, WRONG[i]) == 0) return false;
    LynVal **all = rc->app->starting ? &rc->app->shared : &rc->shared, *x = lyn_obj();
    if (!*all) *all = lyn_obj();
    lyn_obj_set(x, "value", val ? lyn_clone(val) : lyn_null());
    lyn_obj_set_str(x, "who", who);
    lyn_obj_set(*all, key, x);
    return true;
}

const LynVal *lyn_context_shared(const LynReqCtx *rc, const char *key, const char **who) {
    const LynVal *x = rc && key ? lyn_obj_get(rc->shared, key) : NULL;
    if (!x && rc && rc->app && key) x = lyn_obj_get(rc->app->shared, key);
    if (who) *who = lyn_obj_get_str(x, "who", "");
    return lyn_obj_get(x, "value");
}

bool lyn_context_may(LynReqCtx *rc, const char *who) {
    if (strcmp(who, "public") == 0) return true;
    if (strcmp(who, "server") == 0 || !rc->user) return false;
    if (strcmp(who, "auth") == 0) return true;
    if (strncmp(who, "role:", 5) == 0) return strcmp(lyn_obj_get_str(rc->user, "role", ""), who + 5) == 0;
    return lyn_req_can(rc, who);
}

LynVal *lyn_context_first(LynReqCtx *rc, const char *key, bool *closed) {
    const char *who = "";
    const LynVal *v = lyn_context_shared(rc, key, &who);
    *closed = strcmp(who, "server") == 0;
    if (!v || !lyn_context_may(rc, who)) return NULL;
    LynVal *own = lyn_clone(v);
    lyn_db_drop_secrets(own);
    return own;
}

bool context_share_with(const char *name, const LynVal *value, const char *who) {
    if (lyn_context_share(lyn_cur_rc(), name, value, who)) return true;
    (lyn_throw)(500, lyn_fmt("The context %s: say who may have it with \"public\", \"auth\", \"role:staff\", a permission, or \"server\" for nobody", name ? name : ""));
    return false;
}
bool context_share(const char *name, const LynVal *value) { return context_share_with(name, value, "public"); }
LynVal *context_shared(const char *name) {
    const LynVal *v = lyn_context_shared(lyn_cur_rc(), name, NULL);
    return v ? lyn_p(lyn_clone(v)) : NULL;
}
