/* One app in several processes */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#include "lyn_mesh.h"
#include "lyn_client.h"
#include "lyn_activity.h"
#include "lyn_core.h"
#include "lyn_devtools.h"
#include "lyn_names.h"
#include "lyn_crypto.h"
#include "lyn_project.h"
#include "lyn_query.h"
#include "lyn_runtime.h"
#include "lyn_serve.h"
#include "lyn_tx.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SECONDS 60  /* a token works for so long */
#define APART 30    /* seconds that two clocks may differ */
#define WAITS 5.0   /* seconds for the answer of a worker */
#define FOLLOW "LYN_SPLIT_FD"
#define UNSIGNED "This call isn't signed for this service"

struct LynMesh {
    char    name[64];       /* LYN_SERVICE, or "app" */
    bool    worker;
    LynVal *nodes;          /* {"billing": ["http://...", ...]} */
    LynVal *turn;           /* {"billing": 3}: which one is next */
    char   *key;            /* INTERNAL_SERVICE_KEY, or NULL */
    bool    signs;          /* with LYN_SERVICE_SIGNING_KEY */
    uint8_t sk[64];
    LynVal *others;         /* {"gateway": [public key in hex]}: whom it believes, or NULL */
    char    broken[200];    /* a setting that is wrong: then no call is taken or made */
    time_t  since;
};

static void log_it(const LynApp *app, const char *text) {
    char *safe = lyn_mask_secrets(&app->env, text);
    fprintf(stderr, "[lyn] %s\n", safe);
    free(safe);
}

/* A trimmed copy of the next part of *at, up to one of the characters in ends; NULL at the end */
static char *part(const char **at, const char *ends) {
    if (!*at || !**at) return NULL;
    size_t n = strcspn(*at, ends);
    const char *s = *at, *e = s + n;
    *at = *e ? e + 1 : e;
    while (s < e && strchr(" \t\r\n", *s)) s++;
    while (e > s && strchr(" \t\r\n", e[-1])) e--;
    return lyn_strndup(s, (size_t)(e - s));
}

/* {"billing": ["http://..."]} or billing=http://...,http://...;reports=http://... */
static LynVal *nodes_of(const char *text, char *why, size_t cap) {
    LynVal *out = lyn_obj(), *json = NULL;
    text += strspn(text, " \t\r\n");
    if (*text == '{') {
        json = lyn_json_parse_ex(text, strlen(text), 1 << 20, 4, NULL, 0);
        if (!json) snprintf(why, cap, "LYN_SPLIT_SERVICES is no JSON");
        for (size_t i = 0; json && i < json->u.o.len; i++) {
            const LynKV *kv = &json->u.o.entries[i];
            LynVal *l = kv->val && kv->val->type == LYN_ARR ? lyn_clone(kv->val) : lyn_arr();
            if (kv->val && kv->val->type != LYN_ARR) lyn_arr_push(l, lyn_clone(kv->val));
            lyn_obj_set(out, kv->key, l);
        }
        lyn_free(json);
    } else {
        for (char *one; (one = part(&text, ";")); free(one)) {
            const char *eq = strchr(one, '='), *rest = eq ? eq + 1 : "";
            if (!*one) continue;
            LynVal *l = lyn_arr();
            for (char *u; (u = part(&rest, ",")); free(u)) if (*u) lyn_arr_push(l, lyn_str(u));
            char *name = lyn_strndup(one, eq ? (size_t)(eq - one) : strlen(one));
            lyn_obj_set(out, name, l);
            free(name);
        }
    }
    for (size_t i = 0; i < out->u.o.len; i++) {
        LynVal *l = out->u.o.entries[i].val, *done = lyn_arr();
        for (size_t k = 0; k < lyn_arr_len(l); k++) {
            const char *u = lyn_as_str(lyn_arr_get(l, k), ""), *host = strncmp(u, "http://", 7) == 0 ? u + 7 : strncmp(u, "https://", 8) == 0 ? u + 8 : NULL;
            if (!host || !*host || strpbrk(u, " \r\n")) { snprintf(why, cap, "LYN_SPLIT_SERVICES: the address of %.60s begins with http:// or https://", out->u.o.entries[i].key); continue; }
            const char *path = strchr(host, '/');
            LynBuf b;
            lynbuf_init(&b);
            lynbuf_puts(&b, u);
            if (!path || !path[1]) lynbuf_puts(&b, path ? "_lyn/rpc" : "/_lyn/rpc");
            lyn_arr_push(done, lyn_str(b.data));
            lynbuf_free(&b);
        }
        if (!lyn_arr_len(done) && !*why) snprintf(why, cap, "LYN_SPLIT_SERVICES: %.60s has no address", out->u.o.entries[i].key);
        lyn_obj_set(out, out->u.o.entries[i].key, done);
    }
    return out;
}

static bool key_of(const char *text, uint8_t *out, size_t want) {
    size_t n = 0;
    uint8_t *raw = lyn_b64_decode(text, &n);
    bool ok = raw && n == want;
    if (ok) memcpy(out, raw, want);
    if (raw) memset(raw, 0, n);
    free(raw);
    return ok;
}

void lyn_mesh_start(LynApp *app) {
    const char *name = lyn_env_get(&app->env, "LYN_SERVICE", ""), *split = lyn_env_get(&app->env, "LYN_SPLIT_SERVICES", ""), *key = lyn_env_get(&app->env, "INTERNAL_SERVICE_KEY", "");
    const char *sk = lyn_env_get(&app->env, "LYN_SERVICE_SIGNING_KEY", ""), *pks = lyn_env_get(&app->env, "LYN_SERVICE_PUBLIC_KEYS", "");
    lyn_mesh_free(app);
    if (!*name && !*split) return;
    struct LynMesh *m = app->mesh = calloc(1, sizeof(*m));
    m->since = time(NULL);
    snprintf(m->name, sizeof(m->name), "%s", *name ? name : "app");
    m->worker = *name && strcmp(name, "app") != 0 && strcmp(name, "gateway") != 0 && strcmp(name, "primary") != 0;
    m->nodes = nodes_of(split, m->broken, sizeof(m->broken));
    m->turn = lyn_obj();
    if (strlen(name) >= sizeof(m->name)) snprintf(m->broken, sizeof(m->broken), "LYN_SERVICE is too long");
    if (*key && strlen(key) < 32 && lyn_env_is_prod(&app->env)) snprintf(m->broken, sizeof(m->broken), "INTERNAL_SERVICE_KEY needs 32 characters or more in production. This makes one: openssl rand -hex 32");
    else if (*key) m->key = lyn_strdup(key);
    if (*sk) { m->signs = key_of(sk, m->sk, 64); if (!m->signs) snprintf(m->broken, sizeof(m->broken), "LYN_SERVICE_SIGNING_KEY is no key. " LYN_TOOL " service:keygen makes one"); }
    if (pks[strspn(pks, " \t")]) {
        m->others = lyn_obj();
        for (char *one; (one = part(&pks, ",")); free(one)) {
            char *colon = strchr(one, ':');
            uint8_t pk[32];
            if (!*one) continue;
            if (!colon || colon == one || !key_of(colon + 1, pk, 32)) { snprintf(m->broken, sizeof(m->broken), "LYN_SERVICE_PUBLIC_KEYS is name:key,name:key, with the public keys of " LYN_TOOL " service:keygen"); continue; }
            *colon = '\0';
            char hex[65];
            for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", pk[i]);
            if (!lyn_obj_has(m->others, one)) lyn_obj_set(m->others, one, lyn_arr());
            lyn_arr_push(lyn_obj_get(m->others, one), lyn_str(hex));
        }
    }
    if (m->worker && !m->key && !m->others && !*m->broken) snprintf(m->broken, sizeof(m->broken), "the service %s takes no calls: it has no INTERNAL_SERVICE_KEY or LYN_SERVICE_PUBLIC_KEYS", m->name);
    if (m->nodes->u.o.len && !m->key && !m->signs && !*m->broken) snprintf(m->broken, sizeof(m->broken), "no other service can be called: there is no INTERNAL_SERVICE_KEY or LYN_SERVICE_SIGNING_KEY");
    if (*m->broken) log_it(app, m->broken);
    for (size_t i = 0; i <= m->nodes->u.o.len; i++) {
        const char *want = i < m->nodes->u.o.len ? m->nodes->u.o.entries[i].key : m->worker ? m->name : NULL;
        bool there = !want;
        for (size_t k = 0; !there && k < lyn_arr_len(app->services); k++) there = strcmp(lyn_obj_get_str(lyn_arr_get(app->services, k), "service", ""), want) == 0;
        if (!there) fprintf(stderr, "[lyn] no function of this app has " LYN_SAY_SERVICE_OF "\n", want);
    }
}

void lyn_mesh_free(LynApp *app) {
    struct LynMesh *m = app->mesh;
    if (!m) return;
    lyn_free(m->nodes); lyn_free(m->turn); lyn_free(m->others);
    if (m->key) memset(m->key, 0, strlen(m->key));
    free(m->key);
    memset(m, 0, sizeof(*m));
    free(m);
    app->mesh = NULL;
}

static const char *service_of(const LynVal *anns) {
    const LynVal *s = lyn_obj_get(anns, "Service");
    return s ? lyn_as_str(lyn_arr_get(lyn_obj_get(s, "_args"), 0), "default") : NULL;
}
bool lyn_mesh_is_worker(const LynApp *app) { return app->mesh && app->mesh->worker; }
bool lyn_mesh_is_mine(const LynApp *app, const LynVal *anns) { const char *s = service_of(anns); return app->mesh && s && strcmp(s, app->mesh->name) == 0; }
bool lyn_mesh_is_elsewhere(const LynApp *app, const LynVal *anns) { const char *s = app->mesh ? service_of(anns) : NULL; return s && !lyn_mesh_is_mine(app, anns) && lyn_obj_has(app->mesh->nodes, s); }

/* ---------------- Tokens ---------------- */

static char *sealed(const struct LynMesh *m, const char *text) { /* the signature of text */
    uint8_t sig[64];
    size_t n = 32;
    if (m->signs) { lyn_ed25519_sign((const uint8_t *)text, strlen(text), m->sk, sig); n = 64; }
    else {
        char hex[65];
        lyn_hmac_sha256_hex((const uint8_t *)m->key, strlen(m->key), (const uint8_t *)text, strlen(text), hex);
        for (int i = 0; i < 32; i++) { unsigned v = 0; sscanf(hex + i * 2, "%2x", &v); sig[i] = (uint8_t)v; }
    }
    return lyn_b64_encode(sig, n, true);
}

char *lyn_mesh_token(const LynApp *app, const char *audience, const char *body, size_t len, const LynVal *user, const char *ip) {
    const struct LynMesh *m = app->mesh;
    if (!m || *m->broken || (!m->signs && !m->key)) return NULL;
    char hash[65], *jti = lyn_random_hex(16);
    lyn_sha256_hex((const uint8_t *)body, len, hash);
    LynVal *c = lyn_obj();
    lyn_obj_set_str(c, "typ", "service"); lyn_obj_set_str(c, "aud", audience); lyn_obj_set_str(c, "svc", m->name); lyn_obj_set_str(c, "bh", hash); lyn_obj_set_str(c, "jti", jti);
    lyn_obj_set_int(c, "iat", (int64_t)time(NULL)); lyn_obj_set_int(c, "exp", (int64_t)time(NULL) + SECONDS);
    if (ip && *ip) lyn_obj_set_str(c, "ip", ip);
    if (user && user->type == LYN_OBJ) {
        LynVal *u = lyn_clone(user);
        lyn_db_drop_secrets(u);
        if (lyn_obj_has(u, "id")) lyn_obj_set(c, "sub", lyn_clone(lyn_obj_get(u, "id")));
        lyn_obj_set(c, "user", u);
    }
    char *js = lyn_json_stringify(c), *text = lyn_b64_encode((const uint8_t *)js, strlen(js), true);
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%s%s", m->signs ? "ed25519." : "", text);
    char *sig = sealed(m, b.data);
    lynbuf_appendf(&b, ".%s", sig);
    free(sig); free(text); free(js); free(jti);
    lyn_free(c);
    return lynbuf_steal(&b);
}

/* What stands in a token whose signature is right, or NULL */
static LynVal *believed(const struct LynMesh *m, const char *token) {
    const char *dot = strrchr(token, '.'), *mid = m->others ? token + 8 : token;
    if (!dot || (m->others && strncmp(token, "ed25519.", 8) != 0) || mid > dot || memchr(mid, '.', (size_t)(dot - mid))) return NULL;
    char *signed_ = lyn_strndup(token, (size_t)(dot - token)), *text = lyn_strndup(mid, (size_t)(dot - mid));
    size_t n = 0;
    uint8_t *js = lyn_b64_decode(text, &n);
    LynVal *c = NULL;
    if (!m->others) {
        char *want = m->key ? sealed(&(struct LynMesh){.key = m->key}, signed_) : NULL;
        if (want && js && lyn_ct_equal(want, strlen(want), dot + 1, strlen(dot + 1))) c = lyn_json_parse_ex((const char *)js, n, 1 << 16, 16, NULL, 0);
        free(want);
    } else if (js) { /* whoever it says it is has to have signed it */
        uint8_t sig[64], pk[32];
        c = lyn_json_parse_ex((const char *)js, n, 1 << 16, 16, NULL, 0);
        const LynVal *keys = c && c->type == LYN_OBJ ? lyn_obj_get(m->others, lyn_obj_get_str(c, "svc", "")) : NULL;
        bool ok = false;
        if (key_of(dot + 1, sig, 64)) for (size_t i = 0; !ok && i < lyn_arr_len(keys); i++) {
            const char *hex = lyn_as_str(lyn_arr_get(keys, i), "");
            for (int k = 0; k < 32; k++) { unsigned v = 0; sscanf(hex + k * 2, "%2x", &v); pk[k] = (uint8_t)v; }
            ok = lyn_ed25519_verify((const uint8_t *)signed_, strlen(signed_), pk, sig);
        }
        if (!ok) { lyn_free(c); c = NULL; }
    }
    free(js); free(text); free(signed_);
    return c;
}

LynVal *lyn_mesh_check(LynApp *app, const char *token, const char *body, size_t len, int *status, char *err, size_t cap) {
    struct LynMesh *m = app->mesh;
    *status = 500;
    snprintf(err, cap, "This service isn't set up");
    if (!m || *m->broken || (!m->key && !m->others)) { if (m && *m->broken) log_it(app, m->broken); return NULL; }
    *status = 401;
    snprintf(err, cap, UNSIGNED);
    LynVal *c = token && *token ? believed(m, token) : NULL;
    if (!c) return NULL;
    char hash[65];
    lyn_sha256_hex((const uint8_t *)body, len, hash);
    int64_t now = (int64_t)time(NULL), iat = lyn_obj_get_int(c, "iat", 0), exp = lyn_obj_get_int(c, "exp", 0);
    const char *bh = lyn_obj_get_str(c, "bh", ""), *jti = lyn_obj_get_str(c, "jti", "");
    if (c->type == LYN_OBJ && strcmp(lyn_obj_get_str(c, "typ", ""), "service") == 0 && strcmp(lyn_obj_get_str(c, "aud", ""), m->name) == 0 && *lyn_obj_get_str(c, "svc", "") &&
        exp + APART >= now && iat - APART <= now && exp - iat <= 3600 && lyn_ct_equal(bh, strlen(bh), hash, 64) && *jti && strlen(jti) <= 100) {
        if (iat < (int64_t)m->since) { *status = 503; snprintf(err, cap, "The service has just started"); } /* it may have been used before that */
        else if (lyn_replay_check_and_record(&app->replay, jti, (int)(exp + APART - now) + 1)) return c;
        else snprintf(err, cap, "This call was made before");
    }
    lyn_free(c);
    return NULL;
}

/* ---------------- Calls ---------------- */

LynVal *lyn_mesh_forward(LynReqCtx *rc, const char *function, const LynVal *anns, const LynVal *args, int *status, char *err, size_t cap) {
    LynApp *app = rc->app;
    struct LynMesh *m = app->mesh;
    const char *service = service_of(anns);
    const LynVal *urls = lyn_obj_get(m->nodes, service);
    size_t n = lyn_arr_len(urls), first = (size_t)lyn_obj_get_int(m->turn, service, 0);
    lyn_obj_set_int(m->turn, service, (int64_t)(first + 1));
    /* What the function's own process refuses anyway needn't go there */
    if ((lyn_obj_has(anns, "Auth") || lyn_obj_has(anns, "Permission")) && !rc->user) { *status = 401; snprintf(err, cap, "Sign in first"); return NULL; }
    LynVal *call = lyn_obj(), *res = NULL;
    lyn_obj_set_str(call, "fn", function);
    lyn_obj_set(call, "args", args ? lyn_clone(args) : lyn_arr());
    char *body = lyn_json_stringify(call), why[500] = "it has no address";
    bool alone = !db_level(), over = false;
    *status = *m->broken ? 500 : 502;
    if (*m->broken) snprintf(why, sizeof(why), "%s", m->broken);
    for (size_t i = 0; !over && i < (n == 1 ? 2 : n); i++) {
        const char *url = lyn_as_str(lyn_arr_get(urls, (first + i) % n), "");
        char *token = lyn_mesh_token(app, service, body, strlen(body), rc->user, lyn_obj_get_str(rc->req, "ip", ""));
        if (!token) { *status = 500; snprintf(why, sizeof(why), "%.400s", *m->broken ? m->broken : "there is no key"); break; }
        LynCall c = {.method = "POST", .body = body, .len = strlen(body), .type = "application/json", .bearer = token, .timeout = WAITS, .no_redirects = true, .most = 64 << 20};
        LynReply r;
        char said[400] = "";
        /* Others are answered meanwhile. In a transaction they aren't: they would be in it */
        if (alone) lyn_rt_unlock();
        if (i) nanosleep(&(struct timespec){0, 20000000L * (long)i}, NULL);
        bool ok = lyn_http_call(url, &c, &r, said, sizeof(said));
        if (alone) lyn_rt_lock();
        if (!ok) snprintf(why, sizeof(why), "%s", said);
        else if (r.status >= 502 && r.status <= 504) { ok = false; snprintf(why, sizeof(why), "it answered %d", r.status); }
        /* Another one gets the call only when this one can't have begun with it: a payment isn't made twice */
        over = ok || (r.status == 0 && r.reached);
        if (ok) {
            LynVal *a = lyn_json_parse_ex(r.body, r.len, 0, LYN_JSON_OWN_DEPTH, NULL, 0);
            if (a && lyn_obj_get_bool(a, "ok", false) && lyn_obj_has(a, "result")) { *status = 200; res = lyn_clone(lyn_obj_get(a, "result")); }
            else if (a && a->type == LYN_OBJ && r.status >= 400) {
                const LynVal *fields = lyn_obj_get(a, "errors");
                *status = r.status;
                snprintf(err, cap, "%s", lyn_obj_get_str(a, "error", "Server error"));
                rc->retry_after = atoi(lyn_obj_get_str(r.headers, "retry-after", "0"));
                if (r.status == 422 && fields) { lyn_free(rc->err_fields); rc->err_fields = lyn_clone(fields); }
                if (r.status == 401 && strcmp(err, UNSIGNED) == 0) { ok = false; *status = 502; snprintf(why, sizeof(why), "it doesn't believe this process: have both the same key, and is it LYN_SERVICE=%s there?", service); }
            } else if (r.status == 413) { ok = false; snprintf(why, sizeof(why), "a call takes 1 MB of values at most, and this one has %zu bytes", strlen(body)); }
            else { ok = false; snprintf(why, sizeof(why), "it answered %d without JSON", r.status); }
            lyn_free(a);
        }
        lyn_http_reply_free(&r);
        memset(token, 0, strlen(token));
        free(token);
        if (ok) why[0] = '\0';
    }
    if (*why) {
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_appendf(&b, "the service %s: %s", service, why);
        log_it(app, b.data);
        lynbuf_free(&b);
        snprintf(err, cap, "The service %.60s can't be reached", service);
    }
    free(body);
    lyn_free(call);
    return res;
}

void lyn_mesh_answer(LynReqCtx *rc, LynHttpResponse *resp) {
    LynVal *headers = lyn_obj_get(rc->req, "headers"), *raw = lyn_obj_get(rc->req, "raw_body"), *out = lyn_obj(), *body = NULL, *res = NULL;
    const char *bearer = lyn_http_header(headers, "Authorization"), *text = raw && raw->type == LYN_STR ? raw->u.s.ptr : "";
    size_t len = raw && raw->type == LYN_STR ? raw->u.s.len : 0;
    int status = 405;
    char err[512] = "A call is a POST";
    LynVal *c = strcmp(lyn_obj_get_str(rc->req, "method", ""), "POST") != 0 ? NULL :
                lyn_mesh_check(rc->app, bearer && strncmp(bearer, "Bearer ", 7) == 0 ? bearer + 7 : NULL, text, len, &status, err, sizeof(err));
    if (c && (!(body = lyn_json_parse_ex(text, len, 0, LYN_JSON_OWN_DEPTH, NULL, 0)) /* it is signed: the app's own */ || body->type != LYN_OBJ)) { status = 400; snprintf(err, sizeof(err), "The call is no JSON"); }
    else if (c) {
        /* The caller has looked at who it is, and at its address */
        const LynVal *user = lyn_obj_get(c, "user");
        const char *ip = lyn_obj_get_str(c, "ip", "");
        lyn_free(rc->user);
        rc->user = user && user->type == LYN_OBJ ? lyn_clone(user) : NULL;
        if (*ip) lyn_obj_set_str(rc->req, "ip", ip);
        status = 200;
        res = lyn_call_function(rc, lyn_obj_get_str(body, "fn", ""), lyn_obj_get(body, "args"), LYN_CALL_SERVICE, &status, err, sizeof(err));
    }
    lyn_obj_set_bool(out, "ok", res != NULL);
    if (res) lyn_obj_set(out, "result", res);
    else {
        if (status < 400) status = 400;
        lyn_obj_set_str(out, "error", err);
        if (status == 422 && rc->err_fields) lyn_obj_set(out, "errors", lyn_clone(rc->err_fields));
        if (status == 429 && rc->retry_after > 0) { char t[16]; snprintf(t, sizeof(t), "%d", rc->retry_after); lyn_obj_set_str(resp->headers, "Retry-After", t); }
    }
    lyn_http_resp_set_json(resp, status, out);
    lyn_free(out); lyn_free(body); lyn_free(c);
}

LynVal *service_call(const char *function, const LynVal *args) {
    LynReqCtx *rc = lyn_cur_rc();
    int status = 200;
    char err[512] = "";
    if (!rc) return NULL;
    const LynVal *anns = lyn_obj_get(lyn_obj_get(rc->app->functions, function ? function : ""), "annotations");
    LynVal *res = !service_of(anns) ? NULL : lyn_mesh_is_elsewhere(rc->app, anns) ? lyn_mesh_forward(rc, function, anns, args, &status, err, sizeof(err))
                                           : lyn_call_function(rc, function, args, LYN_CALL_SERVER, &status, err, sizeof(err));
    if (!service_of(anns)) { status = 500; snprintf(err, sizeof(err), LYN_SAY_SERVICE_CALL ": %.80s has no " LYN_SAY_SERVICE, function ? function : ""); lyn_app_mistake(rc->app->db, err); return NULL; }
    if (!res) { lyn_throw(status < 400 ? 500 : status, err); return NULL; }
    return lyn_p(res);
}

/* ---------------- serve --split, split:plan ---------------- */

/* The names, each once, in the order of the files */
static LynVal *names(const LynApp *app) {
    LynVal *o = lyn_obj();
    for (size_t i = 0; i < lyn_arr_len(app->services); i++) {
        const LynVal *s = lyn_arr_get(app->services, i);
        const char *n = lyn_obj_get_str(s, "service", "");
        if (!lyn_obj_has(o, n)) lyn_obj_set(o, n, lyn_arr());
        lyn_arr_push(lyn_obj_get(o, n), lyn_clone(lyn_obj_get(s, "fn")));
    }
    return o;
}

static int free_port(int from) {
    for (int p = from; p < 65536 && p < from + 500; p++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0), on = 1;
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)p);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        bool ok = fd >= 0 && bind(fd, (struct sockaddr *)&a, sizeof(a)) == 0;
        if (fd >= 0) close(fd);
        if (ok) return p;
    }
    return 0;
}

static void addresses(LynBuf *b, const LynVal *all, const int *ports, int replicas) {
    for (size_t i = 0; i < all->u.o.len; i++) {
        lynbuf_appendf(b, "%s%s=", i ? ";" : "", all->u.o.entries[i].key);
        for (int k = 0; k < replicas; k++) lynbuf_appendf(b, "%shttp://127.0.0.1:%d", k ? "," : "", ports[i * (size_t)replicas + (size_t)k]);
    }
}

/* The names, read in a process of its own: this one forks later, and the libraries of a Mac don't take it when they were used before */
static LynVal *names_in(const char *dir) {
    int p[2], status = 0;
    if (pipe(p) != 0) { perror("pipe"); return NULL; }
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        LynVal *errors = NULL;
        close(p[0]);
        LynApp *app = lyn_app_load(dir, &errors);
        if (!app) { lyn_print_errors(errors); fflush(NULL); _exit(1); }
        char *js = lyn_json_stringify(names(app));
        for (size_t n = strlen(js), at = 0; at < n;) { ssize_t w = write(p[1], js + at, n - at); if (w <= 0) _exit(1); at += (size_t)w; }
        fflush(NULL);
        _exit(0);
    }
    close(p[1]);
    LynBuf b;
    lynbuf_init(&b);
    char part_[4096];
    for (ssize_t n; pid > 0 && (n = read(p[0], part_, sizeof(part_))) > 0;) lynbuf_append(&b, part_, (size_t)n);
    close(p[0]);
    while (pid > 0 && waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    LynVal *all = pid > 0 && status == 0 && b.len ? lyn_json_parse_ex(b.data, b.len, 1 << 20, 8, NULL, 0) : NULL;
    lynbuf_free(&b);
    return all;
}

/* Does something listen there? A worker does when its app is ready */
static bool answers(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bool ok = fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0;
    if (fd >= 0) close(fd);
    return ok;
}

bool lyn_mesh_split(const char *program, const char *dir, int port, int replicas) {
    LynVal *all = names_in(dir);
    if (!all) return false;
    size_t n = all->u.o.len * (size_t)replicas;
    if (!n) { fprintf(stderr, "No function has " LYN_SAY_SERVICE ": there is nothing to split\n"); lyn_free(all); return false; }
    int pipes[2], *ports = calloc(n, sizeof(int)), next = port + 1;
    if (pipe(pipes) != 0) { perror("pipe"); free(ports); lyn_free(all); return false; }
    fcntl(pipes[1], F_SETFD, FD_CLOEXEC);
    char *key = lyn_random_hex(32), fd[16];
    if (!getenv("INTERNAL_SERVICE_KEY") && !getenv("LYN_SERVICE_SIGNING_KEY")) setenv("INTERNAL_SERVICE_KEY", key, 1);
    snprintf(fd, sizeof(fd), "%d", pipes[0]);
    bool ok = true;
    for (size_t i = 0; ok && i < n; i++) {
        const char *name = all->u.o.entries[i / (size_t)replicas].key;
        ok = (ports[i] = free_port(next)) != 0;
        next = ports[i] + 1;
        fflush(NULL);
        pid_t pid = ok ? fork() : -1;
        if (pid == 0) {
            char p[16];
            snprintf(p, sizeof(p), "%d", ports[i]);
            setenv("LYN_SERVICE", name, 1);
            setenv(FOLLOW, fd, 1);
            unsetenv("LYN_SPLIT_SERVICES");
            execlp(program, program, "serve", dir, "--port", p, "--host", "127.0.0.1", (char *)NULL);
            _exit(127);
        }
        ok = ok && pid > 0;
        if (ok) printf("%s on port %d\n", name, ports[i]);
    }
    for (size_t i = 0; ok && i < n; i++) for (int t = 0; t < 300 && !answers(ports[i]); t++) nanosleep(&(struct timespec){0, 50000000L}, NULL);
    close(pipes[0]); /* (the other end stays open as long as this process lives) */
    LynBuf b;
    lynbuf_init(&b);
    addresses(&b, all, ports, replicas);
    setenv("LYN_SPLIT_SERVICES", b.data, 1);
    setenv("LYN_SERVICE", "gateway", 1);
    lynbuf_free(&b);
    memset(key, 0, strlen(key));
    free(key); free(ports);
    lyn_free(all);
    return ok;
}

/* Watched by a small process of its own: a thread here would be in the way of the fork that comes next (macOS ends such a child
 * when it uses a library of the system) */
void lyn_mesh_follow(void) {
    const char *end = getenv(FOLLOW);
    if (!end || !*end) return;
    int fd = atoi(end);
    pid_t self = getpid();
    unsetenv(FOLLOW);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    fflush(NULL);
    if (fork() != 0) return;
    while (getppid() == self) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        char c;
        if (poll(&p, 1, 500) > 0 && read(fd, &c, 1) <= 0) { kill(self, SIGTERM); break; }
    }
#ifdef LYN_COUNTED
    LYN_COUNTED(); /* (the tests' count of the lines that ran) */
#endif
    _exit(0);
}

void lyn_mesh_plan(const LynApp *app, int port, int replicas) {
    LynVal *all = names(app);
    size_t n = all->u.o.len;
    int *ports = calloc(n * (size_t)replicas + 1, sizeof(int)), next = port;
    for (size_t i = 0; i < n; i++) {
        printf("\n# %s\n", all->u.o.entries[i].key);
        for (int k = 0; k < replicas; k++) {
            ports[i * (size_t)replicas + (size_t)k] = ++next;
            printf("LYN_SERVICE=%s INTERNAL_SERVICE_KEY=$KEY " LYN_TOOL " serve --port %d\n", all->u.o.entries[i].key, next);
        }
    }
    if (n) {
        LynBuf b;
        lynbuf_init(&b);
        addresses(&b, all, ports, replicas);
        printf("\n# what visitors reach\nLYN_SERVICE=gateway INTERNAL_SERVICE_KEY=$KEY LYN_SPLIT_SERVICES='%s' " LYN_TOOL " serve --port %d\n\n"
               "KEY is the same for all, and not APP_KEY: openssl rand -hex 32. On other computers, put their addresses for 127.0.0.1, and --host.\n", b.data, port);
        lynbuf_free(&b);
    }
    free(ports);
    lyn_free(all);
}

LynVal *lyn_mesh_list(const LynApp *app) {
    const struct LynMesh *m = app->mesh;
    LynVal *names = lyn_obj(), *list = lyn_arr(), *out = lyn_obj(); /* names: {"billing": ["charge", ...]} */
    for (size_t i = 0; i < lyn_arr_len(app->services); i++) {
        const LynVal *s = lyn_arr_get(app->services, i);
        const char *name = lyn_obj_get_str(s, "service", "default");
        if (!lyn_obj_has(names, name)) lyn_obj_set(names, name, lyn_arr());
        lyn_arr_push(lyn_obj_get(names, name), lyn_str(lyn_obj_get_str(s, "fn", "")));
    }
    for (size_t i = 0; i < names->u.o.len; i++) {
        const char *name = names->u.o.entries[i].key;
        const LynVal *at = m ? lyn_obj_get(m->nodes, name) : NULL;
        size_t n = lyn_arr_len(at);
        for (size_t k = 0; k < (n ? n : 1); k++) {
            LynVal *o = lyn_obj();
            lyn_obj_set_str(o, "name", name);
            char *url = n ? lyn_mask_message(&app->env, lyn_as_str(lyn_arr_get(at, k), "")) : lyn_strdup("in this process");
            lyn_obj_set_str(o, "url", url);
            free(url);
            lyn_obj_set(o, "prefixes", lyn_clone(names->u.o.entries[i].val));
            lyn_obj_set_int(o, "timeoutSeconds", WAITS);
            lyn_obj_set_int(o, "retries", 0);
            lyn_obj_set_bool(o, "signed", m && (m->key || m->signs));
            lyn_arr_push(list, o);
        }
    }
    lyn_free(names);
    lyn_obj_set_str(out, "self", m && strcmp(m->name, "app") != 0 ? m->name : lyn_obj_get_str(app->config, "name", "app"));
    lyn_obj_set(out, "services", list);
    return out;
}
