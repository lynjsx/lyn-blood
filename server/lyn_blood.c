/* The way into the app and out of it (lyn_blood.h). */
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "lyn_blood.h"
#include "lyn_context.h"
#include "lyn_activity.h"
#include "lyn_core.h"
#include "lyn_gate.h"
#include "lyn_http.h"
#include "lyn_middleware.h"
#include "lyn_ops.h"
#include "lyn_project.h"

#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#if defined(__APPLE__)
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#include <sys/ucontext.h>
#else
#include <link.h>
#include <ucontext.h>
#endif
#include <unistd.h>

/* ================= The library ================= */

/* What the app gets of the server (sdk/bridge.c has the same) */
typedef struct {
    void     (*out)(uint32_t what, const uint8_t *p, size_t n);
    uint64_t (*ask)(uint32_t what, const uint8_t *p, size_t n);
    void     (*answer)(uint8_t *p, size_t n);
    void     (*give_up)(void (*stop)(void));
} LynHost;

typedef struct {
    int (*enter)(uint64_t kind, uint64_t at, const uint8_t *p, size_t n);
    int (*trap_code)(void);
    const char *(*trap_msg)(void);
    void (*stop)(void);               /* ends the call that runs on this thread, as a trap does */
    const char *lo, *hi;              /* its code */
} Lib;
static Lib g_lib;                     /* one app in one process */
enum { COMP = 1, FUNC = 2 };

/* ================= One call into the app ================= */

enum { SPARE = 256 * 1024, RED = 512 * 1024 };
typedef struct Call {
    struct Call *outer;
    LynReqCtx   *rc;
    LynBuf       out, said, asked;
    int          what;                /* what `out` is: 1 HTML, 2 JSON */
    bool         failed;              /* the function ended with a failure: `said` has its text */
    int          status;              /* what the visitor gets for it; 0: 500 */
    bool         left;                /* the answer is there already: a redirect, or "not found" */
    LynNext     *next;                /* for a middleware: what is further in */
    char         at[600];             /* where the app asked for what can't be done: "ui/pages/Index.lynb:12" */
} Call;
static _Thread_local Call *g_call;
static _Thread_local LynNext *g_next;  /* for the call that begins */
static _Thread_local char *g_spare;   /* a small stack to stop on, when the thread's own is full */
static _Thread_local const char *volatile g_why;
static pthread_key_t g_spare_key;
static pthread_once_t g_spare_once = PTHREAD_ONCE_INIT;
static void drop_spare(void *p) { munmap(p, SPARE); }
static void make_key(void) { pthread_key_create(&g_spare_key, drop_spare); }
static bool spare(void) {
    if (g_spare) return true;
    pthread_once(&g_spare_once, make_key);
    void *p = mmap(NULL, SPARE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) return false;
    pthread_setspecific(g_spare_key, p);
    g_spare = p;
    return true;
}

/* ---- too long ---- */
static pthread_mutex_t g_watch_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { bool on; pthread_t who; int64_t until; } g_watch[256];
static pthread_once_t g_watch_once = PTHREAD_ONCE_INIT;
static _Thread_local int g_watch_at = -1;
enum { TIME_IS_UP = SIGUSR2 };

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static void *watch(void *arg) {
    (void)arg;
    bool late = false;
    for (;;) {
        struct timespec nap = {0, late ? 2000000L : 100000000L};
        nanosleep(&nap, NULL);
        int64_t now = now_ms();
        late = false;
        pthread_mutex_lock(&g_watch_mu);
        for (int i = 0; i < 256; i++) if (g_watch[i].on && now > g_watch[i].until) { pthread_kill(g_watch[i].who, TIME_IS_UP); late = true; } /* again and again: it may be in C just now */
        pthread_mutex_unlock(&g_watch_mu);
    }
    return NULL;
}
static void on_time(int sig, siginfo_t *info, void *context) { lyn_guard_signal(sig, info, context); }
static void start_watch(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_time;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigaction(TIME_IS_UP, &sa, NULL);
    pthread_t t;
    if (pthread_create(&t, NULL, watch, NULL) == 0) pthread_detach(t);
}
static void watch_on(const LynApp *app, bool job) {
    int s = app ? atoi(lyn_env_get(&app->env, "LYN_TIMEOUT", "30")) : 30;
    if (s <= 0 || job) return;
    pthread_once(&g_watch_once, start_watch);
    pthread_mutex_lock(&g_watch_mu);
    for (int i = 0; i < 256; i++) if (!g_watch[i].on) {
        g_watch[i].on = true;
        g_watch[i].who = pthread_self();
        g_watch[i].until = now_ms() + (int64_t)s * 1000;
        g_watch_at = i;
        break;
    }
    pthread_mutex_unlock(&g_watch_mu);
}
static void watch_off(void) {
    if (g_watch_at < 0) return;
    pthread_mutex_lock(&g_watch_mu);
    g_watch[g_watch_at].on = false;
    pthread_mutex_unlock(&g_watch_mu);
    g_watch_at = -1;
}

/* ---- a signal in the app's code ---- */

#if defined(__APPLE__) && defined(__aarch64__)
#define SS(u) ((u)->uc_mcontext->__ss)
static uintptr_t get_pc(const ucontext_t *u) { return (uintptr_t)__darwin_arm_thread_state64_get_pc(SS(u)); }
static uintptr_t get_sp(const ucontext_t *u) { return (uintptr_t)__darwin_arm_thread_state64_get_sp(SS(u)); }
static uintptr_t get_lr(const ucontext_t *u) { return (uintptr_t)__darwin_arm_thread_state64_get_lr(SS(u)); }
static void go_to(ucontext_t *u, void (*f)(void), uintptr_t sp) { __darwin_arm_thread_state64_set_pc_fptr(SS(u), f); __darwin_arm_thread_state64_set_sp(SS(u), sp); }
#elif defined(__APPLE__)
static uintptr_t get_pc(const ucontext_t *u) { return (uintptr_t)u->uc_mcontext->__ss.__rip; }
static uintptr_t get_sp(const ucontext_t *u) { return (uintptr_t)u->uc_mcontext->__ss.__rsp; }
static uintptr_t get_lr(const ucontext_t *u) { (void)u; return 0; }
static void go_to(ucontext_t *u, void (*f)(void), uintptr_t sp) { u->uc_mcontext->__ss.__rip = (uint64_t)(uintptr_t)f; u->uc_mcontext->__ss.__rsp = sp - 8; }
#elif defined(__aarch64__)
static uintptr_t get_pc(const ucontext_t *u) { return (uintptr_t)u->uc_mcontext.pc; }
static uintptr_t get_sp(const ucontext_t *u) { return (uintptr_t)u->uc_mcontext.sp; }
static uintptr_t get_lr(const ucontext_t *u) { return (uintptr_t)u->uc_mcontext.regs[30]; }
static void go_to(ucontext_t *u, void (*f)(void), uintptr_t sp) { u->uc_mcontext.pc = (uintptr_t)f; u->uc_mcontext.sp = sp; }
#elif defined(__x86_64__)
static uintptr_t get_pc(const ucontext_t *u) { return (uintptr_t)u->uc_mcontext.gregs[REG_RIP]; }
static uintptr_t get_sp(const ucontext_t *u) { return (uintptr_t)u->uc_mcontext.gregs[REG_RSP]; }
static uintptr_t get_lr(const ucontext_t *u) { (void)u; return 0; }
static void go_to(ucontext_t *u, void (*f)(void), uintptr_t sp) { u->uc_mcontext.gregs[REG_RIP] = (greg_t)(uintptr_t)f; u->uc_mcontext.gregs[REG_RSP] = (greg_t)(sp - 8); }
#else
#error "Lyn Blood runs on macOS and Linux, on x86-64 and arm64"
#endif

static bool in_app(uintptr_t pc) { return g_lib.lo && (const char *)pc >= g_lib.lo && (const char *)pc < g_lib.hi; }

/* Leaving with a longjmp of our own would skip Blood's list of open frames, and the next trap would then walk through memory
 * that is something else: that was the hang after an endless recursion. So the thread goes on in the app's own way out
 * (sdk/bridge.c, lyn_stop), which does what a trap does, on a stack that has room. */
bool lyn_guard_signal(int sig, siginfo_t *info, void *context) {
    ucontext_t *u = context;
    if (!g_call || !u || !g_lib.stop || !g_spare || sig == SIGABRT) return false;
    /* a function that calls no other (memmove) has the app as its caller in the link register, and holds no lock */
    if (!in_app(get_pc(u)) && (sig == TIME_IS_UP || !in_app(get_lr(u)))) return false;
    const uintptr_t at = info ? (uintptr_t)info->si_addr : 0, sp = get_sp(u);
    if (sig == TIME_IS_UP) g_why = "This took too long and was stopped (LYN_TIMEOUT in .env says after how many seconds)";
    else if ((sig == SIGSEGV || sig == SIGBUS) && at > sp - 65536 && at < sp + 65536) g_why = "The stack is full: does a function call itself without an end?";
    else g_why = "The program stopped itself";
    go_to(u, g_lib.stop, ((uintptr_t)g_spare + SPARE - 64) & ~(uintptr_t)15);
    return true;
}

/* ---- what the app calls ---- */

static void host_out(uint32_t what, const uint8_t *p, size_t n) {
    Call *c = g_call;
    if (!c) return;
    if (what == 5) { c->status = p ? (int)strtol((char[12]){n > 0 ? (char)p[0] : 0, n > 1 ? (char)p[1] : 0, n > 2 ? (char)p[2] : 0}, NULL, 10) : 0; return; }
    if (what == 1 || what == 2) { c->what = (int)what; lynbuf_append(&c->out, (const char *)p, n); }
    else { c->failed = true; lynbuf_append(&c->said, (const char *)p, n); }
}

/* A component inside of another: its guards count too */
static bool may_draw(LynReqCtx *rc, const char *comp) {
    char err[256];
    if (!rc || !rc->app) return true;
    const LynVal *meta = lyn_obj_get(rc->app->components, comp);
    return !meta || lyn_guard(rc, lyn_obj_get(meta, "annotations"), comp, err, sizeof(err)) == 0;
}

/* The browser's part of a component goes into the page: the number of this place in it */
static uint64_t island(LynReqCtx *rc, const char *comp) {
    LynVal *info = rc && rc->app ? lyn_obj_get(rc->app->comp_js, comp) : NULL;
    if (!rc) return 0;
    if (!info || !*lyn_obj_get_str(info, "js", "")) return 0; /* nothing in it is alive in the browser: it is plain markup there */
    if (info) rc->needs_lyn = true;
    if (lyn_obj_get_bool(info, "needs_blocks", false))  rc->needs_blocks = true;
    if (lyn_obj_get_bool(info, "needs_context", false)) rc->needs_context = true;
    if (lyn_obj_get_bool(info, "needs_server", false))  rc->needs_server = true;
    if (lyn_obj_get_bool(info, "needs_live", false))    rc->needs_live = true;
    const LynVal *uses = lyn_obj_get(info, "uses"); /* components that its browser code draws: theirs first */
    for (size_t i = 0; i < lyn_arr_len(uses); i++) {
        const char *x = lyn_as_str(lyn_arr_get(uses, i), "");
        if (!lyn_obj_has(rc->used_comps, x)) lyn_obj_set_str(rc->used_comps, x, lyn_obj_get_str(lyn_obj_get(rc->app->components, x), "drawn_js", ""));
    }
    char own[300];
    snprintf(own, sizeof(own), "%s#", comp);
    if (info && !lyn_obj_has(rc->used_comps, own)) lyn_obj_set_str(rc->used_comps, own, lyn_obj_get_str(info, "js", ""));
    return (uint64_t)++rc->island_seq;
}

#include "lyn_services.h"

/* The call ends here. (Blood's frames below this one are let go as by a trap) */
static _Noreturn void leave(Call *c, const char *why) {
    if (why) { lynbuf_free(&c->said); lynbuf_init(&c->said); lynbuf_append(&c->said, why, strlen(why)); g_why = lyn_pstr(lyn_strdup(why)); }
    else c->left = true;
    g_lib.stop();
    abort();
}

static uint64_t host_ask(uint32_t what, const uint8_t *p, size_t n) {
    Call *c = g_call;
    if (!c) return 0;
    char *text = lyn_strndup(n ? (const char *)p : "", n);
    uint64_t r = 0;
    switch (what) {
        case 1: r = may_draw(c->rc, text); break;
        case 2: r = island(c->rc, text); break;
        default: {
            char why[700] = "";
            LynVal *a = lyn_json_own(text, why, sizeof(why)); /* (the app's own: of any size) */
            free(text);
            if (!a) leave(c, why);
            if (what == 100) { /* next.run(): the app is called again inside of this call */
                lyn_free(a);
                if (!c->next) leave(c, "next.run() belongs into a middleware, while it runs");
                lyn_next(c->next);
                return 0;
            }
            if (what == 9) {
                snprintf(c->at, sizeof(c->at), "%s", lyn_as_str(lyn_arr_get(a, 0), ""));
                snprintf(why, sizeof(why), "%s", lyn_as_str(lyn_arr_get(a, 1), ""));
                lyn_free(a);
                leave(c, why);
            }
            lynbuf_free(&c->asked);
            lynbuf_init(&c->asked);
            const LynServed s = lyn_serve_app(c->rc, what, a, &c->asked, why, sizeof(why));
            lyn_free(a);
            if (s == LYN_LEFT) leave(c, NULL);
            if (s == LYN_DENIED) { lynbuf_append(&c->asked, why, strlen(why)); return (uint64_t)1 << 63 | c->asked.len; }
            return c->asked.len;
        }
    }
    free(text);
    return r;
}
static void host_answer(uint8_t *p, size_t n) {
    Call *c = g_call;
    if (c && c->asked.len >= n) memcpy(p, c->asked.data, n);
}
static void host_give_up(void (*stop)(void)) { g_lib.stop = stop; }
static const LynHost g_host = {host_out, host_ask, host_answer, host_give_up};

/* ---- there and back ---- */

/* "assert failed in ui.pages.f (app__ui__pages__a.blood:12)" -> the place in the source */
static bool place_of(const char *msg, char *at, size_t cap, int *line) {
    for (const char *p = msg; (p = strstr(p, ".blood:")); p++) {
        const char *s = p;
        while (s > msg && !strchr(" (\"'", s[-1])) s--;
        char made[400];
        snprintf(made, sizeof(made), "%.*s", (int)(p + 6 - s), s);
        int l = atoi(p + 7);
        const char *c = strchr(p + 7, ':');
        if (lyn_blood_place(made, l, c ? atoi(c + 1) : 1, at, cap, line)) return true;
    }
    return false;
}

static void tell(Call *c, int kind, int r) {
    char at[PATH_MAX] = "", what[1200] = "";
    int line = 0;
    bool there = false;
    if (r == 3) { snprintf(what, sizeof(what), "%s", c->said.data ? c->said.data : "A value has the wrong form"); lyn_throw_at(kind == 1 ? 404 : 422, what, NULL, 0); return; } /* /teas/x, where a number stands: there is no such page */
    if (c->left && r != 1) return;
    if (r == 2 && c->status) { lyn_throw_at(c->status < 400 || c->status > 599 ? 422 : c->status, c->said.data ? c->said.data : "", NULL, 0); return; }
    if (r == 2) snprintf(what, sizeof(what), "%s", c->said.data && *c->said.data ? c->said.data : "The function ended with a failure");
    else if (g_lib.trap_code() == 90) snprintf(what, sizeof(what), "%s", g_why ? g_why : "The call was stopped");
    if (c->at[0] && c->rc && c->rc->app) {
        char *colon = strrchr(c->at, ':');
        if (colon) { line = atoi(colon + 1); snprintf(at, sizeof(at), "%s/%.*s", c->rc->app->root_dir, (int)(colon - c->at), c->at); there = true; }
    }
    if (r != 2 && g_lib.trap_code() != 90) {
        const char *m = g_lib.trap_msg ? g_lib.trap_msg() : NULL;
        snprintf(what, sizeof(what), "%s", m && *m ? m : "The program stopped itself");
        there = place_of(what, at, sizeof(at), &line);
    }
    lyn_throw_at(500, what, there ? lyn_pstr(lyn_strdup(at)) : NULL, line);
    if (!there) {
        LynReqCtx *rc = c->rc;
        char *said = rc && rc->app ? lyn_mask_message(&rc->app->env, what) : NULL;
        fprintf(stderr, "[lyn] %s %s: %s\n", rc && rc->req ? lyn_obj_get_str(rc->req, "method", "") : "", rc && rc->req ? lyn_obj_get_str(rc->req, "path", "") : "", said ? said : what);
        free(said);
    }
}

/* The app's function `at` with the JSON `in`. NULL: it ended otherwise, and the request knows why */
static char *call(LynReqCtx *rc, const LynApp *app, bool job, uint64_t kind, void *fn, const char *in) {
    Call *c = calloc(1, sizeof(Call));
    LynNext *next = g_next;
    char *out = NULL;
    g_next = NULL;
    if (!c || !g_lib.enter || !spare()) { free(c); lyn_throw_at(500, "The app can't be called", NULL, 0); return NULL; }
    lynbuf_init(&c->out); lynbuf_init(&c->said); lynbuf_init(&c->asked);
    c->outer = g_call;
    c->rc = rc;
    c->next = next;
    g_call = c;
    g_why = NULL;
    if (!c->outer) watch_on(app, job);
    int r = g_lib.enter(kind, (uint64_t)(uintptr_t)fn - 1, (const uint8_t *)in, strlen(in));
    if (!c->outer) watch_off();
    g_call = c->outer;
    if (r == 1) out = lynbuf_steal(&c->out);
    else tell(c, kind, r);
    if (r == 1 && !out) out = lyn_strdup("");
    lynbuf_free(&c->out); lynbuf_free(&c->said); lynbuf_free(&c->asked);
    free(c);
    return out;
}

int lynb_depth(void) { int n = 0; for (Call *c = g_call; c; c = c->outer) n++; return n; }

static LynVal *value_of(char *json) {
    char why[200] = "";
    LynVal *v = json && *json ? lyn_json_own(json, why, sizeof(why)) : NULL;
    if (!v && *why) lyn_throw_at(500, why, NULL, 0);
    free(json);
    return v;
}
char *lyn_app_run_comp(LynReqCtx *rc, LynCompFn fn, const LynVal *props, const char *children) {
    LynVal *o = props && props->type == LYN_OBJ ? lyn_clone(props) : lyn_obj();
    lyn_obj_set_str(o, "children", children ? children : "");
    char *in = lyn_json_stringify(o), *out = call(rc, rc->app, false, COMP, (void *)fn, in);
    free(in);
    lyn_free(o);
    return out;
}
LynVal *lyn_app_run_rpc(LynReqCtx *rc, LynRpcFn fn, const LynVal *args) {
    bool job = rc->req && strcmp(lyn_obj_get_str(rc->req, "method", ""), "JOB") == 0;
    char *in = args ? lyn_json_stringify(args) : lyn_strdup("[]");
    LynVal *v = value_of(call(rc, rc->app, job, FUNC, (void *)fn, in));
    free(in);
    return v;
}
LynVal *lyn_app_run_endpoint(LynReqCtx *rc, LynEndpointFn fn) { return value_of(call(rc, rc->app, false, FUNC, (void *)fn, "[]")); }
LynVal *lyn_app_run_job(LynReqCtx *rc, LynJobFn fn, const LynVal *payload, int64_t id, const char *lease) {
    (void)id; (void)lease;
    LynVal *a = payload && payload->type == LYN_ARR ? lyn_clone(payload) : lyn_arr();
    if (payload && payload->type != LYN_ARR) lyn_arr_push(a, lyn_clone(payload));
    char *in = lyn_json_stringify(a);
    LynVal *v = value_of(call(rc, rc->app, true, FUNC, (void *)fn, in));
    free(in);
    lyn_free(a);
    return v;
}
void lyn_app_run_init(LynApp *app, LynInitFn fn) { free(call(lyn_cur_rc(), app, true, FUNC, (void *)fn, "[]")); }
void lyn_app_run_back(void (*fn)(void *), void *arg, const void *code) { (void)code; fn(arg); }

/* The server runs it around something, and it runs what is further in: two calls or more on one stack. What goes wrong in the
 * inner one ends there (its export returns 0), and this one goes on behind its next.run() */
static void run_middleware(LynNext *next, void *fn) {
    LynReqCtx *rc = lyn_cur_rc();
    g_next = next;
    free(call(rc, rc->app, false, FUNC, fn, "[]"));
}

/* ================= A library that was just loaded ================= */

#if !defined(__APPLE__)
static int find_code(struct dl_phdr_info *i, size_t n, void *arg) {
    (void)n;
    const char *in = arg;
    for (int k = 0; k < i->dlpi_phnum; k++) {
        const ElfW(Phdr) *h = &i->dlpi_phdr[k];
        const char *lo = (const char *)(i->dlpi_addr + h->p_vaddr);
        if (h->p_type == PT_LOAD && (h->p_flags & PF_X) && in >= lo && in < lo + h->p_memsz) { g_lib.lo = lo; g_lib.hi = lo + h->p_memsz; return 1; }
    }
    return 0;
}
#endif

static void *index_of(const LynVal *x) { return (void *)(uintptr_t)(strtoull(lyn_obj_get_str(x, "sym", "0"), NULL, 10) + 1); }

typedef struct { const char *name, *path; void *fn; size_t at; } Around;
static size_t deep(const char *path) { size_t n = 0; for (; *path; path++) if (*path == '/' && path[1] && path[1] != '*') n++; return n; }
static int outer_first(const void *a, const void *b) {
    const Around *x = a, *y = b;
    if (deep(x->path) != deep(y->path)) return deep(x->path) < deep(y->path) ? -1 : 1;
    return x->at < y->at ? -1 : 1;
}
/* Every middleware has its name; one with @middleware runs around its address, too: what is for more addresses is further out */
static void add_middleware(LynApp *app) {
    const size_t n = app->functions->u.o.len;
    Around *l = calloc(n + 1, sizeof(Around));
    size_t k = 0;
    LynReqCtx rc, *prev = lyn_cur_rc();
    LynVal *none = lyn_obj();
    lyn_req_init(&rc, app, none);
    lyn_set_cur_rc(&rc);
    for (size_t i = 0; i < n; i++) {
        const char *name = app->functions->u.o.entries[i].key;
        const LynVal *f = app->functions->u.o.entries[i].val, *on = lyn_obj_get(lyn_obj_get(f, "annotations"), "Around");
        if (!on) continue;
        lyn_mw_add(name, NULL, name, run_middleware, index_of(f), NULL);
        const LynVal *path = lyn_arr_get(lyn_obj_get(on, "_args"), 0);
        if (path) l[k++] = (Around){name, lyn_as_str(path, "/"), index_of(f), i};
    }
    qsort(l, k, sizeof(Around), outer_first);
    for (size_t i = 0; i < k; i++) lyn_mw_add(NULL, deep(l[i].path) ? l[i].path : NULL, l[i].name, run_middleware, l[i].fn, NULL);
    lyn_set_cur_rc(prev);
    lyn_req_free(&rc);
    lyn_free(none);
    free(l);
}

bool lyn_blood_register(LynApp *app, char *why, size_t cap) {
    memset(&g_lib, 0, sizeof(g_lib));
    int (*bridge)(uint64_t) = (int (*)(uint64_t))dlsym(app->native_dl, "lyn_bridge");
    *(void **)&g_lib.enter = dlsym(app->native_dl, "lyn_enter");
    *(void **)&g_lib.trap_code = dlsym(app->native_dl, "blood_last_trap_code");
    *(void **)&g_lib.trap_msg = dlsym(app->native_dl, "blood_last_trap_msg");
    if (!bridge || !g_lib.enter || !g_lib.trap_code) { snprintf(why, cap, "The library of the app has no way in: was it made by another version of Lyn?"); return false; }
#if defined(__APPLE__)
    Dl_info d;
    unsigned long size = 0;
    if (dladdr(*(void **)&g_lib.enter, &d)) {
        g_lib.lo = (const char *)getsegmentdata((const struct mach_header_64 *)d.dli_fbase, "__TEXT", &size);
        g_lib.hi = g_lib.lo + size;
    }
#else
    dl_iterate_phdr(find_code, *(void **)&g_lib.enter);
#endif
    bridge((uint64_t)(uintptr_t)&g_host);
    for (size_t i = 0; i < app->components->u.o.len; i++) lyn_app_register_comp(app, app->components->u.o.entries[i].key, (LynCompFn)index_of(app->components->u.o.entries[i].val));
    for (size_t i = 0; i < app->functions->u.o.len; i++) {
        const char *name = app->functions->u.o.entries[i].key;
        const LynVal *f = app->functions->u.o.entries[i].val, *a = lyn_obj_get(f, "annotations");
        lyn_app_register_rpc(app, name, (LynRpcFn)index_of(f));
        lyn_app_register_endpoint(app, name, (LynEndpointFn)index_of(f));
        lyn_app_register_job(app, name, (LynJobFn)index_of(f));
        if (lyn_obj_has(a, "Init")) lyn_app_register_init(app, name, (LynInitFn)index_of(f));
    }
    add_middleware(app);
    return true;
}

