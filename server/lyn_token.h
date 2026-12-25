#ifndef LYN_TOKEN_H
#define LYN_TOKEN_H

/* Signed tokens with a kind and an audience, for links in mails and for programs that call the app; taken back one by
 * one or for a whole account; and signing in with one, without a session (docs/auth-and-middleware.md#tokens). */

#include "lyn_eval.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- For the app ---------------- */

/* auth_issue_token(claims, .kind = "password-reset", .seconds = 1800). What isn't named: kind "token", for this app, an hour */
typedef struct {
    const LynVal *claims;    /* an object: {"sub": 7}. Who has the token can read it */
    const char   *kind;      /* what it is for: "password-reset". "access" signs in */
    const char   *audience;  /* for whom it is */
    int           seconds;   /* how long it is good */
} LynToken;
const char *auth_issue_token(LynToken token);                    /* the text of a signed token; it goes with the request */
typedef struct { const char *token, *kind, *audience; } LynTokenCheck;
LynVal     *auth_verify_token(LynTokenCheck check);              /* what is in it; NULL: changed, of another kind, too old, or taken back */
bool        auth_revoke_token(const LynVal *claims);             /* takes back the one that auth_verify_token gave this for */
bool        auth_revoke_user_tokens(const char *user_id);        /* takes back all of an account until now */
void        auth_use_tokens(void);                               /* in an @Init function: "Authorization: Bearer" with a token of the kind "access" signs in */

#ifndef __cplusplus
#define auth_issue_token(...) auth_issue_token((LynToken){ __VA_ARGS__ })
#define auth_verify_token(...) auth_verify_token((LynTokenCheck){ __VA_ARGS__ })
#endif

/* ---------------- For the server ---------------- */

#define LYN_TOKEN_KIND   "token"  /* of one whose kind nobody named */
#define LYN_TOKEN_ACCESS "access" /* the only one that signs somebody in */
#define LYN_TOKEN_LEEWAY 30       /* seconds that the clocks of two servers may differ */

/* free it; NULL when the kind can't be used */
char   *lyn_token_issue(LynApp *app, const LynVal *claims, const char *kind, const char *audience, int64_t seconds);
/* What is in it, or NULL: changed, of another kind or audience, too old, or taken back */
LynVal *lyn_token_check(LynApp *app, const char *token, const char *kind, const char *audience);
/* False when it couldn't be written down */
bool    lyn_token_take_back(LynApp *app, const char *id, int64_t until);
bool    lyn_token_take_back_all(LynApp *app, const char *account);

/* From now on a token signs in; false when the table of those that were taken back can't be made */
bool    lyn_token_sign_in_on(LynApp *app);

/* With app->token_sign_in: who the request's "Authorization: Bearer ..." says. A token that isn't good is nobody, also
 * when there is a session. Lyn Studio and the Admin Console take sessions only. */
void    lyn_token_sign_in(LynReqCtx *rc);
/* The token that signed this request in is over */
void    lyn_token_sign_out(LynReqCtx *rc);

#ifdef __cplusplus
}
#endif

#endif
