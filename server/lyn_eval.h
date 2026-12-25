#ifndef LYN_EVAL_H
#define LYN_EVAL_H

#include "lyn_val.h"
#include "lyn_html.h"
#include "lyn_db.h"
#include "lyn_auth.h"
#include "lyn_batteries.h"
#include "lyn_compiler.h"
#include <pthread.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LynApp    LynApp;
typedef struct LynReqCtx LynReqCtx;

/* Native compiled C11 function signatures inside loaded app .dylib/.so */
typedef char   *(*LynCompFn)(LynReqCtx *rc, const LynVal *props, const char *children_html);
typedef LynVal *(*LynRpcFn)(LynReqCtx *rc, const LynVal *args);
typedef LynVal *(*LynEndpointFn)(LynReqCtx *rc);
typedef void    (*LynInitFn)(LynApp *app);
typedef LynVal *(*LynJobFn)(LynReqCtx *rc, const LynVal *payload, int64_t job_id, const char *lease);
typedef void    (*LynModuleRegisterFn)(LynApp *app);
typedef LynVal *(*LynAdminRun)(const LynVal *args);

typedef struct {
    char *name;
    void *fn;
} LynNativeSym;

/* Where the parts of a project are (docs/project-structure.md); every path is absolute. From lyn.json's keys, with
 * the standard defaults (ui/pages, ui/components, public, .lyn-cache, database/migrations) and the folders of older
 * projects (bootstrap.c, migrations/, data/, src/pages) still read. */
#define LYN_MAX_SOURCES 16
typedef struct {
    char   root[4096];
    char   sources[LYN_MAX_SOURCES][4096];
    size_t nsources;           /* 0: lyn.json names none, so every folder of the project counts */
    char   pages[4096];        /* "" when lyn.json says "pages": false */
    char   components[4096];
    char   public_dir[4096];
    char   cache[4096];
    char   migrations[4096];
    char   database[4096];     /* "" for one in memory */
    char   storage[4096];      /* uploaded files */
    char   file_cache[4096];   /* CACHE_STORE=file */
    char   mail_log[4096];     /* MAIL_DRIVER=log */
    char   navigation[8];      /* "spa" or "mpa" */
    char   ext[12];            /* what a new source file ends in: LYN_EXT or LYN_EXT_SHORT */
    int    port;
} LynPaths;

/* Shared application runtime */
struct LynApp {
    char           *root_dir;
    LynVal         *config;       /* parsed lyn.json */
    LynPaths       *paths;        /* where pages, components, public files, migrations ... are */
    LynVal         *last_compile; /* {durationMs, compiledFiles, totalFiles, time, timestamp}, for Studio */
    pthread_mutex_t mu;           /* profiler_reqs */
    LynEnv          env;
    LynDb          *db;
    LynPermissions *perms;
    LynRateLimiter  rl;
    LynCache        cache;
    LynDisk         disk;
    LynMailer       mailer;
    LynLive         live;
    LynQueue        queue;
    LynSchedule     schedule;
    LynLife        *life;         /* what the worker of `serve` tells its parent, or NULL */
    LynReplayCache  replay;
    bool            keeps_activity; /* lyn_activity_keep: this process is one of lync's own commands */

    /* Compiled native C11 shared library bundle */
    void           *native_dl;
    const char     *bundle_to;    /* `lynb build`: the folder it makes, or NULL */
    LynNativeSym   *comp_syms;
    size_t          comp_sym_count;
    LynNativeSym   *rpc_syms;
    size_t          rpc_sym_count;
    LynNativeSym   *ep_syms;
    size_t          ep_sym_count;
    LynNativeSym   *job_syms;
    size_t          job_sym_count;
    LynNativeSym   *init_syms;
    size_t          init_sym_count;

    /* Compiled registries */
    LynVal         *components;   /* CompName -> component metadata object */
    LynVal         *comp_js;      /* CompName -> { js, needs_blocks, needs_context, needs_server, needs_live, needs_call } */
    LynCompileResult **files;
    size_t          file_count;
    LynVal         *functions;    /* fnName -> function metadata */
    LynVal         *rpc;          /* wireName -> fnName */
    LynVal         *jobs;         /* jobType -> fnName */
    LynVal         *routes;       /* array of { path, component, file } */
    LynVal         *endpoints;    /* array of { method, path, fn, annotations, file } */
    LynVal         *admin_items;  /* auto-discovered @Admin views */
    LynVal         *admin_groups; /* admin_group(): its name in small letters -> {name, icon, order, description} */
    LynVal         *admin_own;    /* admin_register(): array of {id, title, params, ...}, and what runs, in the same order */
    LynAdminRun    *admin_runs;
    LynVal         *permission_uses; /* array of {key, kind, tag, component, file, line}, for Access Control */
    LynVal         *services;     /* auto-discovered @Service endpoints */
    char           *layout_comp;
    LynVal         *notfound_layouts; /* around it, the outermost first; those of a page are in its route */
    char           *notfound_comp;
    char           *error_page;   /* an app that doesn't compile: the page that says why, for the developer */
    char           *error_text;   /* the same as text, for code that asks */
    char            code_version[17];
    char           *library;      /* the compiled app */
    LynVal         *profiler_reqs;
    struct LynMesh *mesh;         /* the other processes of the app (lyn_mesh.c), or NULL */
    struct LynOAuthList *oauth;   /* oauth_add (lyn_oauth.c) */
    struct LynMwList *mw;         /* app_use, app_middleware (lyn_middleware.c) */
    bool            starting;     /* the @Init functions run now */
    struct LynGates *gates;       /* permissions that a function answers (lyn_gate.c) */
    LynVal         *shared;       /* what contexts begin with for everybody: key -> {value, who} (lyn_context.c) */
    bool            token_sign_in; /* auth_use_tokens (lyn_token.c) */
    bool            token_table;  /* lyn_revoked_tokens is there */
    bool            titles;       /* some component has a title that follows state: the browser asks whose title counts */
};

void  lyn_app_register_comp(LynApp *app, const char *name, LynCompFn fn);
void  lyn_app_register_rpc(LynApp *app, const char *name, LynRpcFn fn);
void  lyn_app_register_endpoint(LynApp *app, const char *name, LynEndpointFn fn);
void  lyn_app_register_job(LynApp *app, const char *name, LynJobFn fn);
void  lyn_app_register_init(LynApp *app, const char *name, LynInitFn fn);

LynCompFn     lyn_app_find_comp(const LynApp *app, const char *name);
LynRpcFn      lyn_app_find_rpc(const LynApp *app, const char *name);
LynEndpointFn lyn_app_find_endpoint(const LynApp *app, const char *name);
LynJobFn      lyn_app_find_job(const LynApp *app, const char *name);

/* Per-request execution context */
struct LynReqCtx {
    LynApp     *app;
    LynPage     page;
    LynSession  session;
    LynContext  ctx;
    LynVal     *req;          /* { method, path, query, params, headers, cookies, body, raw_body, files, ip } */
    LynVal     *user;         /* authenticated user object or NULL */
    int64_t     live_from;    /* the number of the newest live event when the request came */
    int         island_seq;
    bool        needs_lyn;
    bool        needs_blocks;
    bool        needs_context;
    bool        needs_server;
    bool        needs_live;
    bool        needs_call;
    LynVal     *used_comps;   /* CompName -> js string */
    int         depth;
    bool        too_deep;
    bool        dev;
    LynVal     *route_info;   /* for Studio's profiler: {kind, pattern, handler, params} of what answers */
    int         retry_after;
    int         err_status;
    char        err_msg[512];
    const char *err_file;     /* where lyn_throw stands, a text of the compiled app; NULL when it isn't known */
    int         err_line;
    LynVal     *err_fields;   /* {field: [message]} of lyn_throw_invalid, or NULL */

    /* Request-scoped pool (auto-freed in lyn_req_free) */
    LynVal    **pool_vals;
    size_t      pool_val_len;
    size_t      pool_val_cap;
    char      **pool_strs;
    size_t      pool_str_len;
    size_t      pool_str_cap;

    bool        inline_js;    /* the runtime's scripts stand in the page itself (Studio's demos: a frame without an address) */
    const LynVal *layouts;    /* the names of those around this page, the outermost first; NULL: none */
    const char *title_slot;   /* the layout whose slot holds what the title is from; "": it is the outermost layout's, or nobody's */
    struct LynHttpResponse *resp; /* inside a middleware: the answer so far */
    LynVal     *shared;       /* what contexts begin with for this visitor, as in LynApp; or NULL */
    bool        closed_context; /* a component asked for a context that is for the server only: the page is a 500 */
    LynVal     *token;        /* what is in the token that signed this request in, or NULL */
};

void    lyn_req_init(LynReqCtx *rc, LynApp *app, LynVal *req_obj);
void    lyn_req_free(LynReqCtx *rc);
#define LYN_JS_TITLE "{kind:\"title\"" /* stands in the script of a component whose title follows state */
bool    lyn_keeps_slots(const LynApp *app); /* <lyn-slot> around what is in a layout: for links with "spa", and for titles that follow state */
void    lyn_req_no_error(LynReqCtx *rc); /* what was thrown is dealt with */

/* Who calls: the browser (/_lyn/rpc: only functions it may call, their guards, the types of the values), the Admin
 * Console (any function; the console has checked the guards and the values already), the server itself, or another
 * process of the app (only the functions of this one's @Service, like the browser otherwise) */
enum { LYN_CALL_BROWSER = 1, LYN_CALL_ADMIN, LYN_CALL_SERVER, LYN_CALL_SERVICE };

LynVal *lyn_call_function(LynReqCtx *rc, const char *fn_name, const LynVal *args,
                          int from, int *http_status_out, char *err_buf, size_t err_cap);
LynVal *lyn_eval_function(LynReqCtx *rc, const char *fn_name, const LynVal *args,
                          bool is_rpc, int *http_status_out, char *err_buf, size_t err_cap);
LynVal *lyn_eval_endpoint(LynReqCtx *rc, const LynVal *ep_ast, int *status, char *err, size_t cap);
/* /_lyn/oauth/... (lyn_oauth.c): 0, and rc->page says how it goes on; or a status and what the visitor reads */
int  lyn_oauth_handle(LynReqCtx *rc, char *say, size_t cap);
void lyn_oauth_free(LynApp *app);
/* What mail_later puts into the queue (lyn_mail.c) */
#define LYN_MAIL_JOB "lyn:mail"
LynVal *lyn_mail_job(LynReqCtx *rc, const LynVal *payload, int64_t job_id, const char *lease);
LynVal *lyn_run_job(LynReqCtx *rc, const LynVal *job, char *err, size_t cap);

int     lyn_guard(LynReqCtx *rc, const LynVal *annotations, const char *what, char *err, size_t cap);
bool    lyn_req_can(LynReqCtx *rc, const char *perm);
bool    lyn_req_login(LynReqCtx *rc, const LynVal *user);
void    lyn_req_logout(LynReqCtx *rc);
void    lyn_req_known_still(LynReqCtx *rc); /* rc->user, who came without a session: the account may be gone or have another role by now */
/* The account's row now, without looking at the session; NULL when it is gone or there is no table. mark: tells one
 * stored password from another */
LynVal *lyn_account_row(LynApp *app, const LynVal *id, char mark[17]);
/* The table with the accounts, for the Admin Console and Studio: "auth" in lyn.json, else a table users or members.
 * LYN_ACCOUNTS_UNKNOWN: the database can't be read, which isn't the same as an app without accounts */
enum { LYN_ACCOUNTS_UNKNOWN = -1, LYN_ACCOUNTS_NONE, LYN_ACCOUNTS_THERE };
int     lyn_app_accounts(const LynApp *app, char out[97]);
bool    lyn_app_accounts_table(const LynApp *app, char out[97]);

char   *lyn_app_css_version(const LynApp *app);
char   *lyn_render_component(LynReqCtx *rc, const char *comp_name, const LynVal *props, const char *children_html);
char   *lyn_render_page(LynReqCtx *rc, const char *comp_name, const LynVal *props, const char *children_html);
/* "navigation": "spa" in lyn.json; without the key every link loads a whole page */
bool    lyn_app_is_spa(const LynApp *app);
char   *lyn_render_document(LynReqCtx *rc, const char *body_html);

#ifdef __cplusplus
}
#endif

#endif /* LYN_EVAL_H */
