/* Middleware: a list of functions around every request, around an address and what is below it, and by name around one page,
 * endpoint or server function. */
#define _GNU_SOURCE /* dladdr */
#define _DARWIN_C_SOURCE
#include "lyn_middleware.h"
#include "lyn_http.h"
#include "lyn_names.h"
#include "lyn_runtime.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* name: by name only. fn, or call with what the language keeps for it; label: what Studio shows then */
typedef struct { char *name, *path, *label; LynMiddleware fn; LynMiddlewareWith call; void *with; void (*drop)(void *with); } Entry;
struct LynMwList { Entry *e; size_t n; };

struct LynNext {
    LynReqCtx       *rc;
    LynHttpResponse *resp;
    const Entry    **fns;
    size_t           n, at;
    LynMwLast        last;
    void            *arg;
    bool             answered;  /* the innermost ran */
    bool             refused;
    int              status;
    char             msg[512];
};

static _Thread_local const LynNext *g_around; /* the middleware that runs: what is further in may have refused */

static void let_go(Entry *e) { if (e->drop) e->drop(e->with); free(e->label); free(e->name); free(e->path); }

static void add(const char *name, const char *path, Entry is, const char *who) {
    LynReqCtx *rc = lyn_cur_rc();
    LynApp *app = rc ? rc->app : NULL;
    bool fn = is.fn || is.call;
    if (!app || !fn) { fprintf(stderr, "[lyn] %s: %s\n", who, fn ? LYN_SAY_MW_WHERE : "there is no function"); let_go(&is); return; }
    is.name = name ? lyn_strdup(name) : NULL;
    is.path = path ? lyn_strdup(path) : NULL;
    if (!app->mw) app->mw = (struct LynMwList *)calloc(1, sizeof(struct LynMwList));
    struct LynMwList *l = app->mw;
    for (size_t i = 0; name && i < l->n; i++) if (l->e[i].name && strcmp(l->e[i].name, name) == 0) { let_go(&l->e[i]); l->e[i] = is; return; } /* the last one wins */
    l->e = (Entry *)realloc(l->e, (l->n + 1) * sizeof(Entry));
    l->e[l->n++] = is;
}

void app_use(LynMiddleware fn) { add(NULL, NULL, (Entry){.fn = fn}, LYN_SAY_APP_USE); }

static void add_path(const char *path, Entry is) {
    if (!path || *path != '/') { fprintf(stderr, "[lyn] middleware for \"%s\": a path begins with /\n", path ? path : ""); let_go(&is); return; }
    size_t n = strlen(path);
    if (n >= 2 && strcmp(path + n - 2, "/*") == 0) n -= 2;            /* "/admin" and "/admin/" and "/admin/" "*" are the same */
    while (n > 0 && path[n - 1] == '/') n--;
    char *p = lyn_strndup(path, n);
    add(NULL, p, is, LYN_SAY_APP_USE_PATH);
    free(p);
}
void app_use_path(const char *path, LynMiddleware fn) { add_path(path, (Entry){.fn = fn}); }

void app_middleware(const char *name, LynMiddleware fn) {
    if (!name || !*name) { fprintf(stderr, "[lyn] " LYN_SAY_APP_MIDDLEWARE ": it needs a name\n"); return; }
    add(name, NULL, (Entry){.fn = fn}, LYN_SAY_APP_MIDDLEWARE);
}

void lyn_mw_add(const char *name, const char *path, const char *label, LynMiddlewareWith call, void *with, void (*drop)(void *with)) {
    Entry is = {.label = lyn_strdup(label ? label : ""), .call = call, .with = with, .drop = drop};
    if (path) add_path(path, is); else add(name && *name ? name : NULL, NULL, is, "a middleware");
}

void lyn_mw_free(LynApp *app) {
    struct LynMwList *l = app ? app->mw : NULL;
    if (!l) return;
    for (size_t i = 0; i < l->n; i++) let_go(&l->e[i]);
    free(l->e);
    free(l);
    app->mw = NULL;
}

LynVal *lyn_mw_list(const LynApp *app, bool named) {
    LynVal *out = lyn_arr();
    const struct LynMwList *l = app ? app->mw : NULL;
    for (size_t i = 0; l && i < l->n; i++) {
        const Entry *e = &l->e[i];
        if ((e->name != NULL) != named) continue;
        if (named) { lyn_arr_push(out, lyn_str(e->name)); continue; }
        Dl_info is;
        void *at;
        memcpy(&at, &e->fn, sizeof(at)); /* ISO C has no cast for this */
        bool known = e->fn && dladdr(at, &is) && is.dli_sname && is.dli_saddr == at; /* (Linux doesn't know a static one) */
        char text[600];
        snprintf(text, sizeof(text), "%.200s%s%.300s", e->label ? e->label : known ? is.dli_sname : "a static function", e->path ? " for " : "", !e->path ? "" : *e->path ? e->path : "/");
        lyn_arr_push(out, lyn_str(text));
    }
    return out;
}

/* The path as the router reads it: %61dmin is admin, and // is / */
static char *plain_path(const char *raw) {
    char *d = lyn_path_decode(raw, strlen(raw)), *w = d;
    for (const char *r = d; *r; r++) if (!(*r == '/' && r[1] == '/')) *w++ = *r;
    *w = '\0';
    return d;
}

static bool below(const char *path, const char *top) {
    size_t n = strlen(top);
    return strncmp(path, top, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

/* The error is dealt with. What it said about each field stays: the answer of a server function has it */
static void clear_error(LynReqCtx *rc) {
    LynVal *fields = rc->err_fields;
    rc->err_fields = NULL;
    lyn_req_no_error(rc);
    rc->err_fields = fields;
}

static void refuse(LynNext *x, int status, const char *msg) {
    x->refused = true;
    x->status = status;
    snprintf(x->msg, sizeof(x->msg), "%s", msg);
}

void lyn_next(LynNext *x) {
    if (!x || x->refused) return;
    LynReqCtx *rc = x->rc;
    if (x->at >= x->n) {
        if (x->answered) { fprintf(stderr, "[lyn] a middleware called " LYN_MW_NEXT " twice: the second one does nothing\n"); return; }
        x->answered = true;
        LynReqCtx *prev = lyn_cur_rc();
        const LynNext *before = g_around;
        g_around = NULL;
        x->last(rc, x->resp, x->arg);
        g_around = before;
        lyn_set_cur_rc(prev);
        clear_error(rc); /* what the page or function threw is in the answer already */
        return;
    }
    size_t me = x->at++;
    LynHttpResponse *outer = rc->resp;
    rc->resp = x->resp;
    LynReqCtx *prev = lyn_cur_rc();
    lyn_set_cur_rc(rc);
    clear_error(rc);
    const LynNext *before = g_around;
    g_around = x;
    if (x->fns[me]->call) x->fns[me]->call(x, x->fns[me]->with); else x->fns[me]->fn(x);
    g_around = before;
    lyn_set_cur_rc(prev);
    rc->resp = outer;
    if (x->refused) return;
    if (rc->err_status) { refuse(x, rc->err_status, rc->err_msg[0] ? rc->err_msg : "Error"); clear_error(rc); return; }
    if (x->answered) return;
    /* It didn't go on: with an answer of its own, or with none, which is a no */
    if (rc->page.redirect_url || rc->page.is_raw) refuse(x, rc->page.status, "Refused");
    else refuse(x, rc->page.status >= 400 ? rc->page.status : 403, "You may not do this");
}

bool lyn_mw_run(LynReqCtx *rc, LynHttpResponse *resp, const LynVal *names, LynMwLast last, void *arg, int *status, char *err, size_t cap) {
    const struct LynMwList *l = rc->app ? rc->app->mw : NULL;
    size_t most = names ? lyn_arr_len(names) : l ? l->n : 0;
    LynNext x;
    memset(&x, 0, sizeof(x));
    x.rc = rc; x.resp = resp; x.last = last; x.arg = arg;
    if (!most) { last(rc, resp, arg); return true; }
    x.fns = (const Entry **)calloc(most, sizeof(Entry *));
    if (names) {
        for (size_t i = 0; i < most; i++) {
            const char *name = lyn_as_str(lyn_arr_get(names, i), "");
            const Entry *fn = NULL;
            for (size_t k = 0; l && k < l->n; k++) if (l->e[k].name && strcmp(l->e[k].name, name) == 0) fn = &l->e[k];
            if (!fn) { /* a guard that isn't there lets nobody in */
                fprintf(stderr, "[lyn] " LYN_SAY_MIDDLEWARE_OF ": there is no middleware with this name. " LYN_SAY_MW_NAME "\n", name, name);
                refuse(&x, 500, "Server error");
            }
            x.fns[x.n++] = fn;
        }
    } else {
        char *path = plain_path(lyn_obj_get_str(rc->req, "path", "/"));
        for (size_t i = 0; i < l->n; i++) if (!l->e[i].name && (!l->e[i].path || below(path, l->e[i].path))) x.fns[x.n++] = &l->e[i];
        free(path);
    }
    lyn_next(&x);
    free(x.fns);
    if (x.refused) {
        if (status) *status = x.status;
        if (err) snprintf(err, cap, "%s", x.msg);
    }
    return !x.refused;
}

void req_set(const char *name, const LynVal *value) {
    LynReqCtx *rc = lyn_cur_rc();
    if (!rc || !name) return;
    LynVal *all = lyn_obj_get(rc->req, "_set");
    if (!all) lyn_obj_set(rc->req, "_set", all = lyn_obj());
    lyn_obj_set(all, name, value ? lyn_clone(value) : lyn_null());
}

LynVal *req_get(const char *name) {
    LynReqCtx *rc = lyn_cur_rc();
    const LynVal *v = rc && name ? lyn_obj_get(lyn_obj_get(rc->req, "_set"), name) : NULL;
    return v ? lyn_p(lyn_clone(v)) : NULL;
}

/* ---------------- The answer, for code after lyn_next ---------------- */

int res_status(void) { LynReqCtx *rc = lyn_cur_rc(); return g_around && g_around->refused && !(rc && rc->page.redirect_url) ? g_around->status : rc && rc->resp && rc->resp->status ? rc->resp->status : rc ? rc->page.status : 0; }

const char *res_header(const char *name) {
    LynReqCtx *rc = lyn_cur_rc();
    if (!rc || !name) return "";
    if (lyn_strcasecmp(name, "Content-Type") == 0 && rc->resp && rc->resp->ctype) return rc->resp->ctype;
    const char *v = lyn_http_header(rc->page.headers, name);
    if (!v && rc->resp) v = lyn_http_header(rc->resp->headers, name);
    return v ? v : "";
}

void res_set_header(const char *name, const char *value) { LynReqCtx *rc = lyn_cur_rc(); if (rc && name && *name) lyn_page_set_header(&rc->page, name, value ? value : ""); }

const char *res_body(size_t *len) {
    LynReqCtx *rc = lyn_cur_rc();
    const LynHttpResponse *r = rc ? rc->resp : NULL;
    if (len) *len = r && r->body ? r->body_len : 0;
    return r && r->body ? r->body : "";
}
