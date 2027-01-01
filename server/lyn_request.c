/* From what a client sent to the request that the app reads: for Lyn's own server, for `lync test`, and for a server of yours
 * that has Lyn in it (docs/deploying.md) */
#define _POSIX_C_SOURCE 200809L
#include "lyn_batteries.h"
#include "lyn_core.h"
#include "lyn_devtools.h"
#include "lyn_http.h"
#include "lyn_ascii.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Is it this type, with or without "; charset=..."? */
static bool type_is(const char *ct, const char *want) {
    size_t n = strlen(want);
    return ct && lyn_strncasecmp(ct, want, n) == 0 && (!ct[n] || ct[n] == ';' || isspace((unsigned char)ct[n]));
}

const char *lyn_text_wrong(const char *s, size_t len, bool coded) {
    char *plain = NULL;
    if (coded) { /* as it stands in an address or in a form: %41 */
        size_t n = 0;
        plain = (char *)malloc(len + 1);
        for (size_t i = 0; i < len; i++) {
            unsigned v;
            if (s[i] == '%' && i + 2 < len && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2]) && sscanf(s + i + 1, "%2x", &v) == 1) { plain[n++] = (char)v; i += 2; }
            else plain[n++] = s[i];
        }
        s = plain;
        len = n;
    }
    const char *wrong = len && memchr(s, '\0', len) ? "has a NUL in it" : NULL;
    for (size_t i = 0, n; i < len && !wrong; i += n) if (!(n = lyn_utf8_at((const unsigned char *)s + i, len - i))) wrong = "isn't UTF-8";
    free(plain);
    return wrong;
}

/* \u0000 in a text of JSON, and not a \\ with u0000 behind it */
static bool json_has_nul(const char *s, size_t len) {
    for (size_t i = 0; i + 5 < len; i++) if (s[i] == '\\') { if (memcmp(s + i + 1, "u0000", 5) == 0) return true; i++; }
    return false;
}

LynVal *lyn_http_request(const LynApp *app, const char *method, const char *target, LynVal *headers, const char *body, size_t len, const char *peer, int *status) {
    const char *qmark = strchr(target, '?'), *ct;
    LynVal *req = lyn_obj();
    int bad = 0;
    if (!headers) headers = lyn_obj();
    ct = lyn_http_header(headers, "Content-Type");
    lyn_obj_set_str(req, "method", method);
    lyn_obj_set(req, "path", lyn_strn(target, qmark ? (size_t)(qmark - target) : strlen(target)));
    lyn_obj_set(req, "query", lyn_parse_query(qmark ? qmark + 1 : ""));
    lyn_obj_set_str(req, "query_string", qmark ? qmark + 1 : "");
    lyn_obj_set(req, "params", lyn_obj());
    lyn_obj_set(req, "cookies", lyn_parse_cookies(lyn_http_header(headers, "Cookie")));
    lyn_obj_set(req, "raw_body", lyn_strn(body ? body : "", body ? len : 0));
    char *ip = lyn_resolve_client_ip(peer, lyn_http_header(headers, "X-Forwarded-For"), lyn_env_get(&app->env, "TRUSTED_PROXIES", ""));
    lyn_obj_set_str(req, "ip", ip);
    lyn_obj_set_str(req, "peer", peer);
    free(ip);

    /* A text ends at a NUL in C and in the databases, and they refuse what isn't UTF-8: what comes behind would be lost, or
     * U+FFFD would stand in its place. Nobody types that, so it is refused: 400, in a path 404 (lyn_route_match) */
    const char *wrong = qmark ? lyn_text_wrong(qmark + 1, strlen(qmark + 1), true) : NULL, *where = "query";
    LynVal *fields = NULL, *files = NULL;
    const char *not_text = NULL;
    bool broken = false;
    if (body && len > 0 && type_is(ct, "application/json")) {
        not_text = json_has_nul(body, len) ? "The body has a NUL in a text" : memchr(body, '\0', len) ? "The body has a NUL in it" : lyn_text_wrong(body, len, false) ? "The body isn't UTF-8" : NULL;
        fields = not_text ? NULL : lyn_json_parse_ex(body, len, LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, NULL, 0);
        for (size_t i = 0; !fields && !not_text && i < len && !broken; i++) broken = !isspace((unsigned char)body[i]);
    } else if (body && len > 0 && type_is(ct, "application/x-www-form-urlencoded")) {
        if (!wrong && (wrong = lyn_text_wrong(body, len, true))) where = "form";
        if (!wrong) {
            char *text = lyn_strndup(body, len);
            fields = lyn_parse_query(text);
            free(text);
        }
    } else if (body && len > 0 && type_is(ct, "multipart/form-data")) {
        char why[128];
        LynVal *mp = lyn_parse_multipart(ct, body, len, why, sizeof(why));
        if (mp) {
            fields = lyn_clone(lyn_obj_get(mp, "fields"));
            files  = lyn_clone(lyn_obj_get(mp, "files"));
            lyn_free(mp);
        } else if (strncmp(why, "NUL", 3) == 0) { wrong = "has a NUL in a name"; where = "form"; }
        else bad = 413;
        for (size_t i = 0; fields && fields->type == LYN_OBJ && i < fields->u.o.len && !wrong; i++) {
            const LynKV *kv = &fields->u.o.entries[i];
            if ((wrong = lyn_text_wrong(kv->key, strlen(kv->key), false)) || (wrong = lyn_text_wrong(kv->val->u.s.ptr, kv->val->u.s.len, false))) where = "form";
        }
        for (size_t i = 0; i < lyn_arr_len(files) && !wrong; i++) /* (in the file itself may be anything) */
            for (int k = 0; k < 2 && !wrong; k++) {
                const char *name = lyn_obj_get_str(lyn_arr_get(files, i), k ? "field" : "filename", "");
                if ((wrong = lyn_text_wrong(name, strlen(name), false))) where = "form";
            }
    }
    if (wrong) {
        bad = 400;
        if (!lyn_env_is_prod(&app->env)) fprintf(stderr, "[lyn] %.10s %.200s is refused: its %s %s\n", method, lyn_obj_get_str(req, "path", ""), where, wrong);
    }
    lyn_obj_set(req, "headers", headers);
    lyn_obj_set(req, "body", fields ? fields : lyn_obj());
    if (not_text) { lyn_obj_set_str(req, "bad_json", not_text); lyn_obj_set_bool(req, "bad_text", true); }
    else if (broken) lyn_obj_set_str(req, "bad_json", "The body isn't JSON"); /* the app's own addresses refuse it; Lyn's say it their own way */
    if (files) lyn_obj_set(req, "files", files);
    if (!bad) return req;
    if (status) *status = bad;
    lyn_free(req);
    return NULL;
}
