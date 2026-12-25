#ifndef LYN_OAUTH_H
#define LYN_OAUTH_H

/* Signing in with another site (docs/oauth.md): Google, GitHub, Microsoft, Discord, and every one with OpenID Connect.
 *
 *     static void signed_in(const LynOAuthUser *who) { ... auth_login(row); }
 *
 *     // @Init
 *     void sign_ins(void) { oauth_use("github", env_get("GITHUB_ID"), env_get("GITHUB_SECRET"), signed_in); }
 *
 *     <a href="/_lyn/oauth/github">Sign in with GitHub</a>
 *
 * Lyn does the way there and back: PKCE, state, nonce, the exchange of the code. */

#include "lyn_val.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char   *provider;         /* "github" */
    const char   *id;               /* that of the person there: never empty. Find accounts by provider and id */
    const char   *email;            /* NULL unless the provider says that it is theirs */
    const char   *unverified_email; /* NULL, or one that anybody may have typed there: never find an account by it */
    const char   *name;             /* or "" */
    const char   *avatar;           /* the address of a picture, or "" */
    const char   *access_token;     /* to ask the provider for more */
    const char   *refresh_token;    /* or "" */
    const LynVal *raw;              /* all that the provider said */
} LynOAuthUser;

typedef struct {
    const char *name;               /* "google", "github", "microsoft", "discord", or your own with .issuer */
    const char *id, *secret;        /* what the provider gave the app */
    void      (*done)(const LynOAuthUser *who); /* signs in with auth_login, or refuses with lyn_throw */
    void      (*done_with)(const LynOAuthUser *who, void *with); /* instead of done, for a language whose functions carry something */
    void       *with;
    void      (*drop)(void *with);
    const char *issuer;             /* "https://login.example.com": it is asked for its addresses */
    const char *scopes;             /* "openid email profile" */
    const char *after;              /* where the visitor goes then: "/" */
    const char *ca_file;
} LynOAuth;

bool        oauth_add(LynOAuth provider);                      /* in an @Init function; false: a setting is missing, and the log says which */
const char *oauth_url(const char *name, const char *next);     /* where a sign-in begins; next: a page of this site, or NULL */

#ifdef __cplusplus
}
#endif

#ifndef __cplusplus
#define oauth_add(...) oauth_add((LynOAuth){__VA_ARGS__})
/* The short form */
#define oauth_use(site, client, word, fn) oauth_add(.name = site, .id = client, .secret = word, .done = fn)
#endif

#endif
