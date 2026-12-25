/* OAuth 2 with PKCE, and OpenID Connect */
#define _POSIX_C_SOURCE 200809L
#include "lyn_oauth.h"
#include "lyn_activity.h"
#include "lyn_client.h"
#include "lyn_core.h"
#include "lyn_crypto.h"
#include "lyn_http.h"
#include "lyn_runtime.h"
#include "lyn_tx.h"
#include "lyn_names.h"
#include "lyn_ascii.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#undef oauth_add

#define COOKIE "lyn_oauth"
#define AT "/_lyn/oauth/"

typedef struct LynOAuthList {
    struct Provider { char *name, *id, *secret, *issuer, *scopes, *after, *ca_file; void (*done)(const LynOAuthUser *); void (*done_with)(const LynOAuthUser *, void *); void *with; void (*drop)(void *); LynVal *found; time_t until; } *all;
    size_t n;
} List;

typedef struct { const char *name, *authorize, *token, *user, *scopes, *more, *issuer; } Known;
static const Known KNOWN[] = {
    {"google", "https://accounts.google.com/o/oauth2/v2/auth", "https://oauth2.googleapis.com/token", "https://openidconnect.googleapis.com/v1/userinfo", "openid email profile", "&prompt=select_account", "https://accounts.google.com"},
    {"github", "https://github.com/login/oauth/authorize", "https://github.com/login/oauth/access_token", "https://api.github.com/user", "read:user user:email", "", NULL},
    {"microsoft", "https://login.microsoftonline.com/common/oauth2/v2.0/authorize", "https://login.microsoftonline.com/common/oauth2/v2.0/token", "https://graph.microsoft.com/oidc/userinfo", "openid email profile", "", "https://login.microsoftonline.com/"},
    {"discord", "https://discord.com/api/oauth2/authorize", "https://discord.com/api/oauth2/token", "https://discord.com/api/users/@me", "identify email", "", NULL},
    {NULL, NULL, NULL, NULL, NULL, NULL, NULL}};

static const Known *known(const char *name) { for (int i = 0; KNOWN[i].name; i++) if (strcmp(KNOWN[i].name, name) == 0) return &KNOWN[i]; return NULL; }
static LynApp *app_of(void) { LynReqCtx *rc = lyn_cur_rc(); return rc ? rc->app : NULL; }
static struct Provider *find(LynApp *app, const char *name) {
    List *l = app ? app->oauth : NULL;
    for (size_t i = 0; l && i < l->n; i++) if (strcmp(l->all[i].name, name) == 0) return &l->all[i];
    return NULL;
}

static char *copy(const char *s) { return lyn_strdup(s ? s : ""); }
static void drop(struct Provider *p) { if (p->drop) p->drop(p->with); free(p->name); free(p->id); free(p->secret); free(p->issuer); free(p->scopes); free(p->after); free(p->ca_file); lyn_free(p->found); }
void lyn_oauth_free(LynApp *app) {
    List *l = app->oauth;
    for (size_t i = 0; l && i < l->n; i++) drop(&l->all[i]);
    if (l) free(l->all);
    free(l);
    app->oauth = NULL;
}

/* https, or http to this computer: for trying things out */
static bool safe_url(const char *u) {
    if (strncmp(u, "https://", 8) == 0) return u[8] != '\0';
    static const char *const HERE[] = {"http://localhost", "http://127.0.0.1", "http://[::1]", NULL};
    for (int i = 0; HERE[i]; i++) { size_t n = strlen(HERE[i]); if (strncmp(u, HERE[i], n) == 0 && (!u[n] || strchr(":/", u[n]))) return true; }
    return false;
}

bool oauth_add(LynOAuth o) {
    LynApp *app = app_of();
    const char *name = o.name ? o.name : "";
    const char *why = !app ? "there is no app here" : !*name || strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789-_") != strlen(name) ? "the name of a provider has small letters, digits, - and _" :
                      !o.id || !*o.id ? "it has no " LYN_SAY_OAUTH_ID : !o.done && !o.done_with ? "it has no " LYN_SAY_OAUTH_DONE : !o.issuer && !known(name) ? "it isn't google, github, microsoft or discord, and has no " LYN_SAY_OAUTH_ISSUER :
                      o.issuer && !safe_url(o.issuer) ? "its " LYN_SAY_OAUTH_ISSUER " begins with https://" : o.after && !lyn_redirect_is_safe(o.after, strlen(o.after), 0) ? "its " LYN_SAY_OAUTH_AFTER " is a page of this site" : NULL;
    if (why) { fprintf(stderr, "[lyn] sign-in with %.60s: %s\n", name, why); if (o.drop) o.drop(o.with); return false; }
    if (!app->oauth) app->oauth = (List *)calloc(1, sizeof(List));
    List *l = app->oauth;
    struct Provider *p = find(app, name);
    if (p) drop(p);
    else { l->all = realloc(l->all, (l->n + 1) * sizeof(*l->all)); p = &l->all[l->n++]; }
    *p = (struct Provider){copy(name), copy(o.id), copy(o.secret), copy(o.issuer), copy(o.scopes), copy(o.after ? o.after : "/"), copy(o.ca_file), o.done, o.done_with, o.with, o.drop, NULL, 0};
    size_t n = strlen(p->issuer);
    while (n && p->issuer[n - 1] == '/') p->issuer[--n] = '\0';
    return true;
}

const char *oauth_url(const char *name, const char *next) {
    if (!next || !*next) return lyn_fmt(AT "%s", name ? name : "");
    char *e = lyn_url_encode(next, strlen(next));
    const char *u = lyn_fmt(AT "%s?next=%s", name ? name : "", e);
    free(e);
    return u;
}

/* ---------------- The way there ---------------- */

static bool no(char *why, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, cap, fmt, ap);
    va_end(ap);
    return false;
}

/* The provider may be slow, and the app answers others meanwhile. (Not inside a transaction that a middleware began: they would be in it) */
static bool call(const char *url, const LynCall *c, LynReply *r, char *err, size_t cap) {
    bool alone = !db_level();
    if (alone) lyn_rt_unlock();
    bool ok = lyn_http_call(url, c, r, err, cap);
    if (alone) lyn_rt_lock();
    return ok;
}

/* {authorize, token, user, issuer, scopes, more}: of a known one, or what its issuer says; lyn_free it */
static LynVal *addresses(struct Provider *p, char *why, size_t cap) {
    if (p->found && time(NULL) < p->until) return lyn_clone(p->found);
    LynVal *o = lyn_obj();
    const Known *k = known(p->name);
    if (!*p->issuer) {
        lyn_obj_set_str(o, "authorize", k->authorize); lyn_obj_set_str(o, "token", k->token); lyn_obj_set_str(o, "user", k->user);
        lyn_obj_set_str(o, "issuer", k->issuer ? k->issuer : ""); lyn_obj_set_str(o, "scopes", k->scopes); lyn_obj_set_str(o, "more", k->more);
    } else {
        LynReply r;
        LynCall c = {.timeout = 10, .most = 1 << 20, .no_redirects = true, .ca_file = *p->ca_file ? p->ca_file : NULL};
        char err[400];
        LynBuf u;
        lynbuf_init(&u);
        lynbuf_appendf(&u, "%s/.well-known/openid-configuration", p->issuer);
        bool ok = call(u.data, &c, &r, err, sizeof(err)) || no(why, cap, "%s", err);
        if (ok && r.status != 200) ok = no(why, cap, "%s answered %d", u.data, r.status);
        LynVal *d = ok ? lyn_json_parse_ex(r.body, r.len, 1 << 20, 32, NULL, 0) : NULL;
        const char *a = lyn_obj_get_str(d, "authorization_endpoint", ""), *t = lyn_obj_get_str(d, "token_endpoint", ""), *who = lyn_obj_get_str(d, "userinfo_endpoint", ""), *is = lyn_obj_get_str(d, "issuer", "");
        size_t il = strlen(is);
        while (il && is[il - 1] == '/') il--;
        if (ok && (il != strlen(p->issuer) || strncmp(is, p->issuer, il) != 0)) ok = no(why, cap, "%s says that it is another issuer", u.data);
        if (ok && (!safe_url(a) || !safe_url(t) || (*who && !safe_url(who)))) ok = no(why, cap, "%s names an address without https", u.data);
        if (ok) { lyn_obj_set_str(o, "authorize", a); lyn_obj_set_str(o, "token", t); lyn_obj_set_str(o, "user", who); lyn_obj_set_str(o, "issuer", is); lyn_obj_set_str(o, "scopes", "openid email profile"); lyn_obj_set_str(o, "more", ""); }
        lyn_free(d);
        lyn_http_reply_free(&r);
        lynbuf_free(&u);
        if (!ok) { lyn_free(o); return NULL; }
    }
    lyn_free(p->found);
    p->found = o;
    p->until = time(NULL) + 3600;
    return lyn_clone(o);
}

/* Where the provider sends the visitor back to. In production the app says where it lives: a request may claim any name */
static char *callback(const LynReqCtx *rc, const char *name, char *why, size_t cap) {
    const char *base = lyn_env_get(&rc->app->env, "APP_URL", ""), *host = lyn_http_header(lyn_obj_get(rc->req, "headers"), "Host");
    LynBuf b;
    lynbuf_init(&b);
    if (*base) {
        lynbuf_puts(&b, base);
        while (b.len && b.data[b.len - 1] == '/') b.data[--b.len] = '\0';
        if (!safe_url(b.data)) { no(why, cap, "APP_URL begins with https://"); lynbuf_free(&b); return NULL; }
    } else {
        if (lyn_env_is_prod(&rc->app->env) || !host || host[strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]")]) { no(why, cap, "set APP_URL to the address of the site, such as https://example.com"); return NULL; }
        lynbuf_appendf(&b, "http%s://%s", rc->session.secure ? "s" : "", host);
    }
    lynbuf_appendf(&b, AT "%s/callback", name);
    return lynbuf_steal(&b);
}

static void seal(const LynReqCtx *rc, const char *text, size_t n, char hex[65]) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "lyn-oauth-state:"); /* nothing else that this key signs passes for one */
    lynbuf_append(&b, text, n);
    const char *key = lyn_env_app_key(&rc->app->env);
    lyn_hmac_sha256_hex((const uint8_t *)key, strlen(key), (const uint8_t *)b.data, b.len, hex);
    lynbuf_free(&b);
}

static void set_cookie(LynReqCtx *rc, const char *value, bool https) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, COOKIE "=%s; Path=" AT "; HttpOnly; SameSite=Lax; Max-Age=%d%s", value, *value ? 600 : 0, https ? "; Secure" : "");
    lyn_page_add_cookie(&rc->page, b.data);
    lynbuf_free(&b);
}

static void param(LynBuf *b, const char *name, const char *v) { char *e = lyn_url_encode(v, strlen(v)); lynbuf_appendf(b, "%s%s=%s", b->len && b->data[b->len - 1] != '?' ? "&" : "", name, e); free(e); }

static bool begin(LynReqCtx *rc, struct Provider *p, char *why, size_t cap) {
    LynVal *a = addresses(p, why, cap);
    char *back = a ? callback(rc, p->name, why, cap) : NULL;
    if (!back) { lyn_free(a); return false; }
    const char *next = lyn_obj_get_str(lyn_obj_get(rc->req, "query"), "next", "");
    if (strlen(next) > 1000 || !lyn_redirect_is_safe(next, strlen(next), 0)) next = "";
    LynPkce k;
    lyn_pkce_generate(&k);
    char *nonce = lyn_random_b64url(24), mac[65];
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "p", p->name); lyn_obj_set_str(o, "s", k.state); lyn_obj_set_str(o, "v", k.verifier); lyn_obj_set_str(o, "n", nonce); lyn_obj_set_str(o, "to", next);
    lyn_obj_set_int(o, "exp", (int64_t)time(NULL) + 600);
    char *js = lyn_json_stringify(o), *text = lyn_b64_encode((const uint8_t *)js, strlen(js), true);
    seal(rc, text, strlen(text), mac);
    LynBuf c, u;
    lynbuf_init(&c); lynbuf_init(&u);
    lynbuf_appendf(&c, "%s.%s", text, mac);
    set_cookie(rc, c.data, strncmp(back, "https:", 6) == 0);
    const char *to = lyn_obj_get_str(a, "authorize", ""), *issuer = lyn_obj_get_str(a, "issuer", "");
    lynbuf_appendf(&u, "%s%s", to, strchr(to, '?') ? "&" : "?");
    param(&u, "client_id", p->id); param(&u, "redirect_uri", back); param(&u, "response_type", "code"); param(&u, "state", k.state);
    param(&u, "scope", *p->scopes ? p->scopes : lyn_obj_get_str(a, "scopes", ""));
    param(&u, "code_challenge", k.challenge); param(&u, "code_challenge_method", "S256");
    if (*issuer) param(&u, "nonce", nonce);
    lynbuf_puts(&u, lyn_obj_get_str(a, "more", ""));
    bool ok = lyn_page_redirect(&rc->page, u.data, 302, true) || no(why, cap, "the address of the provider can't be used");
    lyn_page_set_header(&rc->page, "Cache-Control", "no-store");
    lynbuf_free(&c); lynbuf_free(&u);
    free(js); free(text); free(nonce); free(back);
    lyn_free(o); lyn_free(a);
    lyn_pkce_free(&k);
    return ok;
}

/* ---------------- And back ---------------- */

/* What begin() put into the cookie, or NULL */
static LynVal *remembered(const LynReqCtx *rc, const struct Provider *p) {
    const char *c = lyn_obj_get_str(lyn_obj_get(rc->req, "cookies"), COOKIE, ""), *dot = strchr(c, '.');
    if (!dot) return NULL;
    char mac[65];
    seal(rc, c, (size_t)(dot - c), mac);
    if (!lyn_ct_equal(mac, 64, dot + 1, strlen(dot + 1))) return NULL;
    char *text = lyn_strndup(c, (size_t)(dot - c));
    size_t n = 0;
    uint8_t *js = lyn_b64_decode(text, &n);
    LynVal *o = js ? lyn_json_parse_ex((const char *)js, n, 8192, 4, NULL, 0) : NULL;
    free(text); free(js);
    if (o && lyn_obj_get_int(o, "exp", 0) >= (int64_t)time(NULL) && strcmp(lyn_obj_get_str(o, "p", ""), p->name) == 0) return o;
    lyn_free(o);
    return NULL;
}

/* What the provider answers as JSON, or NULL */
static LynVal *ask(const struct Provider *p, const char *url, const LynVal *form, const char *token, const char *what, char *why, size_t cap) {
    LynVal *h = lyn_obj(), *v = NULL;
    lyn_obj_set_str(h, "Accept", "application/json");
    LynCall c = {.headers = h, .form = form, .bearer = token, .timeout = 10, .most = 1 << 20, .no_redirects = true, .ca_file = *p->ca_file ? p->ca_file : NULL};
    LynReply r;
    char err[400];
    if (!call(url, &c, &r, err, sizeof(err))) no(why, cap, "%s: %s", what, err);
    else if (r.status < 200 || r.status > 299) { /* only its word for the error: the rest may hold a key */
        LynVal *e = lyn_json_parse_ex(r.body, r.len, 1 << 20, 16, NULL, 0);
        no(why, cap, "%s: the provider answered %d %.100s", what, r.status, lyn_obj_get_str(e, "error", ""));
        lyn_free(e);
    } else if (!(v = lyn_json_parse_ex(r.body, r.len, 1 << 20, 32, NULL, 0))) no(why, cap, "%s: the answer is no JSON", what);
    lyn_http_reply_free(&r);
    lyn_free(h);
    return v;
}

/* The part of an id token that speaks of the person. It came from the provider itself over TLS, so its signature needn't be
 * looked at (OpenID Connect Core 3.1.3.7, 6); for whom it is, until when, and that it answers this question do */
static LynVal *claims(const char *token, const char *issuer, const char *client, const char *nonce, char *why, size_t cap) {
    const char *a = strchr(token, '.'), *b = a ? strchr(a + 1, '.') : NULL;
    char *mid = b ? lyn_strndup(a + 1, (size_t)(b - a - 1)) : NULL;
    size_t n = 0;
    uint8_t *js = mid ? lyn_b64_decode(mid, &n) : NULL;
    LynVal *c = js ? lyn_json_parse_ex((const char *)js, n, 1 << 20, 16, NULL, 0) : NULL;
    free(mid); free(js);
    if (!c) { no(why, cap, "the id token can't be read"); return NULL; }
    const char *iss = lyn_obj_get_str(c, "iss", "");
    const LynVal *aud = lyn_obj_get(c, "aud");
    bool mine = aud && aud->type == LYN_STR && strcmp(lyn_as_str(aud, ""), client) == 0, same = strcmp(iss, issuer) == 0;
    for (size_t i = 0; aud && aud->type == LYN_ARR && i < lyn_arr_len(aud); i++) mine = mine || strcmp(lyn_as_str(lyn_arr_get(aud, i), ""), client) == 0;
    if (strcmp(issuer, "https://login.microsoftonline.com/") == 0) same = strncmp(iss, issuer, strlen(issuer)) == 0; /* each company has one of its own */
    if (strcmp(issuer, "https://accounts.google.com") == 0) same = same || strcmp(iss, "accounts.google.com") == 0;
    const char *said = lyn_obj_get_str(c, "nonce", "");
    bool ok = !same ? no(why, cap, "the id token is of another issuer") : !mine ? no(why, cap, "the id token is for another app") :
              lyn_as_int(lyn_obj_get(c, "exp"), 0) + 60 < (int64_t)time(NULL) ? no(why, cap, "the id token is over") :
              !lyn_ct_equal(said, strlen(said), nonce, strlen(nonce)) ? no(why, cap, "the id token answers another sign-in") : true;
    if (ok) return c;
    lyn_free(c);
    return NULL;
}

/* A text or a number that isn't empty; the text is of the request */
static const char *word(const LynVal *o, const char *key) {
    const LynVal *v = lyn_obj_get(o, key);
    if (!v || (v->type != LYN_STR && v->type != LYN_INT)) return NULL;
    char *t = lyn_to_cstr_alloc(v);
    lyn_pstr(t);
    return t[strspn(t, " \t\r\n")] ? t : NULL;
}
static bool yes(const LynVal *v) { return v && ((v->type == LYN_BOOL && lyn_is_truthy(v)) || (v->type == LYN_STR && strcmp(lyn_as_str(v, ""), "true") == 0)); }
static const char *first(const LynVal *o, const char *const *keys) { for (int i = 0; keys[i]; i++) { const char *t = word(o, keys[i]); if (t) return t; } return NULL; }

static bool person(struct Provider *p, const LynVal *a, const LynVal *tokens, const char *nonce, LynOAuthUser *who, LynVal **raw, char *why, size_t cap) {
    const char *token = lyn_obj_get_str(tokens, "access_token", ""), *issuer = lyn_obj_get_str(a, "issuer", ""), *at = lyn_obj_get_str(a, "user", "");
    LynVal *c = NULL;
    if (*issuer && !(c = claims(lyn_obj_get_str(tokens, "id_token", ""), issuer, p->id, nonce, why, cap))) return false;
    *raw = *at ? ask(p, at, NULL, token, "the profile", why, cap) : lyn_obj();
    if (!*raw || (*raw)->type != LYN_OBJ) { lyn_free(c); return *raw ? no(why, cap, "the profile is no object") : false; }
    if (c) { /* the profile has to be of the same person */
        const char *sub = word(c, "sub"), *other = word(*raw, "sub");
        if (!sub || (other && strcmp(sub, other) != 0)) { lyn_free(c); return no(why, cap, "the profile is of somebody else"); }
        for (size_t i = 0; i < c->u.o.len; i++) if (!lyn_obj_has(*raw, c->u.o.entries[i].key)) lyn_obj_set(*raw, c->u.o.entries[i].key, lyn_clone(c->u.o.entries[i].val));
        lyn_free(c);
    }
    static const char *const ID[] = {"sub", "id", NULL}, *const NAME[] = {"name", "displayName", "global_name", "username", "login", NULL}, *const MAIL[] = {"email", "mail", "userPrincipalName", NULL}, *const PIC[] = {"avatar_url", "picture", NULL};
    who->provider = p->name;
    who->id = first(*raw, ID);
    if (!who->id) return no(why, cap, "the profile has no id, so nobody can be signed in with it");
    who->name = first(*raw, NAME);
    who->avatar = first(*raw, PIC);
    const char *mail = first(*raw, MAIL);
    bool sure = false;
    if (strcmp(p->name, "github") == 0 && !*p->issuer) { /* the profile shows any address; this list says which one is theirs */
        LynVal *all = ask(p, "https://api.github.com/user/emails", NULL, token, "the addresses", why, cap);
        for (size_t i = 0; i < lyn_arr_len(all); i++) {
            const LynVal *e = lyn_arr_get(all, i);
            if (yes(lyn_obj_get(e, "verified")) && yes(lyn_obj_get(e, "primary")) && word(e, "email")) { mail = word(e, "email"); sure = true; }
        }
        lyn_free(all); /* (an app without the scope for it knows no address, and signs in all the same) */
    } else if (strcmp(p->name, "discord") == 0 && !*p->issuer) {
        sure = yes(lyn_obj_get(*raw, "verified"));
        const char *pic = word(*raw, "avatar");
        if (pic) who->avatar = lyn_fmt("https://cdn.discordapp.com/avatars/%s/%s.png", who->id, pic);
    } else if (strcmp(p->name, "microsoft") != 0) sure = yes(lyn_obj_get(*raw, "email_verified")); /* (a company's admin writes there what they like) */
    if (sure) who->email = mail; else who->unverified_email = mail;
    who->name = who->name ? who->name : "";
    who->avatar = who->avatar ? who->avatar : "";
    who->access_token = token;
    who->refresh_token = lyn_obj_get_str(tokens, "refresh_token", "");
    who->raw = *raw;
    return true;
}

static bool finish(LynReqCtx *rc, struct Provider *p, int *status, char *say, size_t say_cap, char *why, size_t cap) {
    const LynVal *q = lyn_obj_get(rc->req, "query");
    const char *code = lyn_obj_get_str(q, "code", ""), *state = lyn_obj_get_str(q, "state", ""), *refused = lyn_obj_get_str(q, "error", "");
    LynVal *was = remembered(rc, p);
    char *back = callback(rc, p->name, why, cap);
    if (!back) { lyn_free(was); *status = 500; return false; }
    set_cookie(rc, "", strncmp(back, "https:", 6) == 0); /* once, whatever comes of it */
    const char *want = lyn_obj_get_str(was, "s", "");
    bool ok = true;
    if (!was || !*state || !lyn_ct_equal(want, strlen(want), state, strlen(state))) { ok = no(why, cap, "the state isn't that of this visitor, or older than 10 minutes"); snprintf(say, say_cap, "This sign-in is over. Begin again."); }
    else if (*refused || !*code) { ok = no(why, cap, "the provider says %.60s", *refused ? refused : "nothing"); snprintf(say, say_cap, "You weren't signed in."); }
    LynVal *a = ok ? addresses(p, why, cap) : NULL;
    LynVal *form = lyn_obj(), *tokens = NULL, *raw = NULL;
    LynOAuthUser who = {0};
    if (ok) {
        *status = 502;
        lyn_obj_set_str(form, "grant_type", "authorization_code"); lyn_obj_set_str(form, "client_id", p->id); lyn_obj_set_str(form, "client_secret", p->secret);
        lyn_obj_set_str(form, "code", code); lyn_obj_set_str(form, "redirect_uri", back); lyn_obj_set_str(form, "code_verifier", lyn_obj_get_str(was, "v", ""));
        tokens = a ? ask(p, lyn_obj_get_str(a, "token", ""), form, NULL, "the code", why, cap) : NULL;
        ok = tokens && (*lyn_obj_get_str(tokens, "access_token", "") || no(why, cap, "the code: the provider gave no token %.60s", lyn_obj_get_str(tokens, "error", "")));
        ok = ok && person(p, a, tokens, lyn_obj_get_str(was, "n", ""), &who, &raw, why, cap);
    }
    if (ok) {
        const char *to = lyn_obj_get_str(was, "to", "");
        *status = 0;
        if (p->done_with) p->done_with(&who, p->with); else p->done(&who);
        if (!rc->err_status && !rc->page.redirect_url && !rc->page.is_raw) lyn_page_redirect(&rc->page, *to ? to : p->after, 302, false);
        lyn_page_set_header(&rc->page, "Cache-Control", "no-store");
    }
    lyn_free(form); lyn_free(tokens); lyn_free(raw); lyn_free(was); lyn_free(a);
    free(back);
    return ok;
}

/* 0: the page of rc says how it goes on. Otherwise a status with what the visitor reads */
int lyn_oauth_handle(LynReqCtx *rc, char *say, size_t cap) {
    const char *path = lyn_obj_get_str(rc->req, "path", "") + strlen(AT), *slash = strchr(path, '/');
    char name[80], why[700] = "";
    snprintf(name, sizeof(name), "%.*s", (int)(slash ? (size_t)(slash - path) : strlen(path)), path);
    struct Provider *p = find(rc->app, name);
    bool back = slash && strcmp(slash, "/callback") == 0;
    snprintf(say, cap, "There is no such page");
    if (!p || (slash && !back) || strcmp(lyn_obj_get_str(rc->req, "method", ""), "GET") != 0) return 404;
    snprintf(say, cap, "The sign-in didn't work. Try again.");
    int status = back ? 400 : 502;
    LynReqCtx *prev = lyn_cur_rc();
    lyn_set_cur_rc(rc);
    bool ok = back ? finish(rc, p, &status, say, cap, why, sizeof(why)) : begin(rc, p, why, sizeof(why));
    lyn_set_cur_rc(prev);
    if (ok && rc->err_status) { snprintf(say, cap, "%s", rc->err_msg); return rc->err_status; }
    if (ok) return 0;
    char *safe = lyn_mask_secrets(&rc->app->env, why);
    fprintf(stderr, "[lyn] sign-in with %s: %s\n", p->name, safe);
    free(safe);
    return status;
}
