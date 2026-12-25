#ifndef LYN_CLIENT_H
#define LYN_CLIENT_H

/* Requests to other servers (docs/http-client.md).
 *
 *     LynReply *r = http_get("https://api.example.com/teas");
 *     if (!http_ok(r)) { lyn_throw(502, "The other shop doesn't answer"); return NULL; }
 *     LynVal *teas = http_json(r);
 *
 *     LynReply *r = http_send("https://api.example.com/teas", .json = tea, .bearer = env_get("SHOP_KEY"), .timeout = 5); */

#include "lyn_val.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char   *method;       /* NULL: "GET", or "POST" with .json, .form or .body */
    const LynVal *headers;      /* {"Accept": "text/csv"} */
    const LynVal *query;        /* {q: "tea"}: behind the address */
    const char   *bearer;       /* a token: Authorization: Bearer ... */
    const char   *user, *password; /* Authorization: Basic ... */
    const LynVal *json;
    const LynVal *form;         /* {name: "Ann"} as a form sends it */
    const char   *body;         /* anything else, with its .type */
    size_t        len;          /* of body; 0: up to its end */
    const char   *type;         /* "text/csv" */
    double        timeout;      /* seconds for all of it; 0: 10 */
    size_t        most;         /* bytes of the answer; 0: 10 MB */
    bool          public_only;  /* for an address that a visitor gave: never this computer or a private network */
    bool          to_private;   /* a redirect may lead to one */
    bool          no_redirects;
    const char   *ca_file;      /* the authority that signed the certificate, when this computer doesn't know it */
} LynCall;

typedef struct {
    int         status;         /* 0: there was no answer, and error says why */
    const char *body;           /* never NULL */
    size_t      len;
    LynVal     *headers;        /* {"content-type": "..."}: names in small letters */
    const char *url;            /* where it came from, after the redirects */
    const char *error;          /* "" when there was an answer */
    bool        reached;        /* the other server was there, so it may have done what was asked, also without an answer */
} LynReply;

LynReply   *http_send(const char *url, LynCall c);
LynReply   *http_get(const char *url);
bool        http_ok(const LynReply *r);                       /* 200 to 299 */
LynVal     *http_json(const LynReply *r);                     /* NULL when it is none */
const char *http_header(const LynReply *r, const char *name); /* "" when it isn't there */

/* For tests: what begins with this address is answered here, and from the first one on nothing leaves this computer */
void        http_fake(const char *url, int status, const char *body);
LynVal     *http_sent(void);                                  /* [{method, url, headers, body}] since the first http_fake */
void        http_fake_end(void);

/* For what isn't the app's code: with nothing of the request's memory */
bool lyn_http_call(const char *url, const LynCall *c, LynReply *out, char *why, size_t cap);
void lyn_http_reply_free(LynReply *r);
/* name=value&... of an object */
char *lyn_form_encode(const LynVal *fields);

#ifdef __cplusplus
}
#endif

#ifndef __cplusplus
#define http_send(url, ...) http_send(url, (LynCall){__VA_ARGS__})
#endif

#endif
