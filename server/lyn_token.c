#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_token.h"

#include "lyn_auth.h"
#include "lyn_core.h"
#include "lyn_crypto.h"
#include "lyn_http.h"
#include "lyn_remote.h"
#include "lyn_runtime.h"
#include "lyn_tx.h"
#include "lyn_names.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MOST_SECONDS 315360000 /* ten years */

static int64_t micros(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* ---------------- What was taken back ---------------- */

/* "t:" and the id of a token, until it would have ended anyway; or "u:" and an account: all of its tokens from before that microsecond */
static bool has_table(LynApp *app, bool make) {
    if (!app->db) return false;
    if (app->token_table) return true;
    if (!make) {
        LynVal *all = lyn_db_tables(app->db);
        for (size_t i = 0; i < lyn_arr_len(all); i++) if (strcmp(lyn_as_str(lyn_arr_get(all, i), ""), "lyn_revoked_tokens") == 0) app->token_table = true;
        lyn_free(all);
        return app->token_table;
    }
    if (lyn_db_kind(app->db) == LYN_MYSQL && lyn_db_level(app->db) > 0) return false; /* a new table would end the transaction there */
    return app->token_table = lyn_own_script(app->db, "CREATE TABLE IF NOT EXISTS lyn_revoked_tokens (name VARCHAR(190) NOT NULL PRIMARY KEY, until_s BIGINT NOT NULL, before_us BIGINT NOT NULL);");
}

/* Of any length, and never the text itself: a long name would be cut off by some databases, and then be another one's */
static LynVal *named(char kind, const char *what) {
    char hex[65], name[68];
    lyn_sha256_hex((const uint8_t *)what, strlen(what), hex);
    snprintf(name, sizeof(name), "%c:%s", kind, hex);
    return lyn_str(name);
}

static bool write_down(LynApp *app, LynVal *name, int64_t until, int64_t before) {
    LynVal *v = lyn_arr();
    lyn_arr_push(v, name);
    lyn_arr_push(v, lyn_int(until));
    lyn_arr_push(v, lyn_int(before));
    bool ok = has_table(app, false) || has_table(app, true);
    if (ok) {
        LynVal *now = lyn_arr();
        lyn_arr_push(now, lyn_int((int64_t)time(NULL)));
        lyn_own_exec(app->db, "DELETE FROM lyn_revoked_tokens WHERE until_s > 0 AND until_s < ?", now);
        lyn_free(now);
        ok = lyn_own_exec(app->db, "INSERT INTO lyn_revoked_tokens (name, until_s, before_us) VALUES (?, ?, ?) "
                                   "ON CONFLICT(name) DO UPDATE SET until_s = excluded.until_s, before_us = excluded.before_us", v) >= 0;
    }
    lyn_free(v);
    return ok;
}

bool lyn_token_take_back(LynApp *app, const char *id, int64_t until) {
    if (!app || !id || !*id) return false;
    int64_t now = (int64_t)time(NULL);
    if (until <= 0) until = now + MOST_SECONDS;
    return write_down(app, named('t', id), until + 2 * LYN_TOKEN_LEEWAY, 0);
}

bool lyn_token_take_back_all(LynApp *app, const char *account) {
    return app && account && *account && write_down(app, named('u', account), 0, micros());
}

/* When the database doesn't answer, no token is good */
static bool taken_back(LynApp *app, const LynVal *claims) {
    if (!has_table(app, false)) return app->db && app->db->last_err[0]; /* without a table nothing was ever taken back */
    LynVal *v = lyn_arr(), *sub = lyn_obj_get(claims, "sub");
    if (!sub) sub = lyn_obj_get(claims, "id");
    char *who = sub ? lyn_to_cstr_alloc(sub) : lyn_strdup("");
    lyn_arr_push(v, named('t', lyn_obj_get_str(claims, "jti", "")));
    lyn_arr_push(v, named('u', who));
    lyn_arr_push(v, lyn_int(lyn_obj_get_int(claims, "iatu", 0)));
    free(who);
    LynVal *rows = lyn_db_try(app->db, "SELECT name FROM lyn_revoked_tokens WHERE (name = ? AND until_s > 0) OR (name = ? AND before_us >= ?)", v);
    if (!rows) app->token_table = false;
    bool yes = !rows || lyn_arr_len(rows) > 0;
    lyn_free(rows);
    lyn_free(v);
    return yes;
}

/* ---------------- Making and checking one ---------------- */

/* "service" is what processes of a split app say to each other, "app" is that of Auth.jwt_sign! */
static bool may_name(const char *kind) { return strcmp(kind, "service") != 0 && strcmp(kind, "app") != 0 && strlen(kind) <= 100; }

char *lyn_token_issue(LynApp *app, const LynVal *claims, const char *kind, const char *audience, int64_t seconds) {
    if (!kind || !*kind) kind = LYN_TOKEN_KIND;
    if (!may_name(kind)) return NULL;
    LynVal *c = claims && claims->type == LYN_OBJ ? lyn_clone(claims) : lyn_obj();
    lyn_db_drop_secrets(c); /* anybody who has the token can read it */
    lyn_obj_del(c, "jti");
    lyn_obj_del(c, "nbf");
    lyn_obj_set_int(c, "iatu", micros());
    char *t = lyn_token_sign(lyn_env_app_key(&app->env), kind, audience && *audience ? audience : NULL, c, (int)(seconds < 1 ? 3600 : seconds > MOST_SECONDS ? MOST_SECONDS : seconds));
    lyn_free(c);
    return t;
}

LynVal *lyn_token_check(LynApp *app, const char *token, const char *kind, const char *audience) {
    char why[200];
    if (!kind || !*kind) kind = LYN_TOKEN_KIND;
    if (!app || !token || !may_name(kind)) return NULL;
    LynVal *c = lyn_token_verify_within(lyn_env_app_key(&app->env), token, kind, audience && *audience ? audience : "lyn-app", LYN_TOKEN_LEEWAY, why, sizeof(why));
    if (c && taken_back(app, c)) { lyn_free(c); c = NULL; }
    return c;
}

/* ---------------- For the app ---------------- */

#ifndef LYN_OWN_TOKEN_CALLS /* in lyn_lang.h of a language that has other calls for this */

static LynApp *here(void) { return lyn_cur_rc() ? lyn_cur_rc()->app : NULL; }

const char *(auth_issue_token)(LynToken t) {
    char *s = here() ? lyn_token_issue(here(), t.claims, t.kind, t.audience, t.seconds) : NULL;
    if (s) return lyn_pstr(s);
    (lyn_throw)(500, "This kind of token belongs to Lyn: take another name");
    return "";
}

LynVal *(auth_verify_token)(LynTokenCheck c) {
    LynVal *v = here() ? lyn_token_check(here(), c.token, c.kind, c.audience) : NULL;
    return v ? lyn_p(v) : NULL;
}

/* A program that goes on as if it were taken back would let the token in again */
static bool taken(bool ok) {
    if (!ok) (lyn_throw)(500, "The token couldn't be taken back: the database didn't write it down");
    return ok;
}
bool auth_revoke_token(const LynVal *claims) {
    const char *id = lyn_obj_get_str(claims, "jti", "");
    if (*id) return taken(lyn_token_take_back(here(), id, lyn_obj_get_int(claims, "exp", 0)));
    (lyn_throw)(500, LYN_SAY_REVOKE_TOKEN " takes what " LYN_SAY_VERIFY_TOKEN " gave");
    return false;
}
bool auth_revoke_user_tokens(const char *user_id) { return taken(lyn_token_take_back_all(here(), user_id)); }

void auth_use_tokens(void) {
    if (!here() || !here()->starting) { (lyn_throw)(500, LYN_SAY_USE_TOKENS " belongs into an " LYN_SAY_INIT " function"); return; }
    if (!lyn_token_sign_in_on(here())) fprintf(stderr, "[lyn] The table of tokens that were taken back can't be made: %s\n", here()->db ? here()->db->last_err : "there is no database");
}

#endif

/* ---------------- Signing in with one ---------------- */

bool lyn_token_sign_in_on(LynApp *app) {
    app->token_sign_in = true;
    return has_table(app, false) || has_table(app, true);
}

void lyn_token_sign_in(LynReqCtx *rc) {
    if (!rc->app || !rc->app->token_sign_in) return;
    const char *path = lyn_obj_get_str(rc->req, "path", ""), *given = lyn_http_header(lyn_obj_get(rc->req, "headers"), "Authorization");
    if (!given || lyn_strncasecmp(given, "Bearer ", 7) != 0) return;
    if (strncmp(path, "/_lyn/", 6) == 0 && strcmp(path, "/_lyn/rpc") != 0 && strncmp(path, "/_lyn/live", 10) != 0) return;
    for (given += 7; *given == ' '; given++) {}
    lyn_free(rc->user);
    rc->user = NULL;
    LynVal *c = lyn_token_check(rc->app, given, LYN_TOKEN_ACCESS, NULL);
    if (!c) return;
    LynVal *id = lyn_obj_get(c, "id");
    if (!id && (id = lyn_obj_get(c, "sub"))) lyn_obj_set(c, "id", lyn_clone(id));
    id = lyn_obj_get(c, "id");
    if (!id || (id->type != LYN_INT && (id->type != LYN_STR || !id->u.s.len))) { lyn_free(c); return; }
    lyn_free(rc->token);
    rc->token = lyn_clone(c);
    static const char *const OWN[] = {"typ", "aud", "iat", "iatu", "exp", "jti", "sub", NULL};
    for (int i = 0; OWN[i]; i++) lyn_obj_del(c, OWN[i]);
    rc->user = c;
    lyn_req_known_still(rc);
    if (!rc->user) { lyn_free(rc->token); rc->token = NULL; }
}

void lyn_token_sign_out(LynReqCtx *rc) {
    if (!rc->token) return;
    if (!lyn_token_take_back(rc->app, lyn_obj_get_str(rc->token, "jti", ""), lyn_obj_get_int(rc->token, "exp", 0))) lyn_throw(500, "The token couldn't be taken back");
    lyn_free(rc->token);
    rc->token = NULL;
}
