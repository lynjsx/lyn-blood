/* The HTTP client: HTTP/1.1, one connection for each request */
#define _POSIX_C_SOURCE 200809L
#include "lyn_client.h"
#include "lyn_core.h"
#include "lyn_crypto.h"
#include "lyn_net.h"
#include "lyn_runtime.h"
#include "lyn_names.h"
#include "lyn_ascii.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef http_send

enum { MOST_HEAD = 64 * 1024, MOST_REDIRECTS = 5 };

typedef struct { bool tls; char host[256]; int port; char *path; } Url;

static bool no(char *why, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, cap, fmt, ap);
    va_end(ap);
    return false;
}

/* http(s)://host[:port]/path?query; what isn't ASCII in the path is written as %XX */
static bool parse(const char *s, Url *u, char *why, size_t cap) {
    memset(u, 0, sizeof(*u));
    u->tls = lyn_strncasecmp(s, "https://", 8) == 0;
    if (!u->tls && lyn_strncasecmp(s, "http://", 7) != 0) return no(why, cap, "an address begins with https:// or http://");
    for (const char *p = s; *p; p++) if ((unsigned char)*p <= ' ' || *p == 0x7f || *p == '\\') return no(why, cap, "the address has a blank, a \\ or a control character in it");
    s += u->tls ? 8 : 7;
    size_t n = strcspn(s, "/?#");
    if (memchr(s, '@', n)) return no(why, cap, "the address has a name or a password in it: use " LYN_SAY_USER_PASSWORD);
    const char *end = s + n, *h = s;
    size_t hn;
    if (*s == '[') {
        const char *close = (const char *)memchr(s, ']', n);
        if (!close) return no(why, cap, "the address has no host");
        h = s + 1; hn = (size_t)(close - h); s = close + 1;
    } else { hn = strcspn(s, ":/?#"); s += hn; }
    if (!hn || hn >= sizeof(u->host)) return no(why, cap, "the address has no host");
    for (size_t i = 0; i < hn; i++) {
        if (!isalnum((unsigned char)h[i]) && !strchr("-._:", h[i])) return no(why, cap, "the host of an address has letters of the English alphabet: write xn--...");
        u->host[i] = (char)tolower((unsigned char)h[i]);
    }
    u->port = u->tls ? 443 : 80;
    if (*s == ':') {
        char *e;
        long p = strtol(s + 1, &e, 10);
        if (!isdigit((unsigned char)s[1]) || p < 1 || p > 65535 || e != end) return no(why, cap, "the address has no port behind the :");
        u->port = (int)p;
    } else if (s != end) return no(why, cap, "the address has no host");
    LynBuf b;
    lynbuf_init(&b);
    if (*end != '/') lynbuf_putc(&b, '/');
    for (const char *p = end; *p && *p != '#'; p++) if ((unsigned char)*p < 0x80) lynbuf_putc(&b, *p); else lynbuf_appendf(&b, "%%%02X", (unsigned char)*p);
    u->path = lynbuf_steal(&b);
    return true;
}

char *lyn_form_encode(const LynVal *fields) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    for (size_t i = 0; fields && fields->type == LYN_OBJ && i < fields->u.o.len; i++) {
        const LynKV *kv = &fields->u.o.entries[i];
        const LynVal *list = kv->val && kv->val->type == LYN_ARR ? kv->val : NULL;
        char *name = lyn_url_encode(kv->key, strlen(kv->key));
        for (size_t j = 0; j < (list ? lyn_arr_len(list) : 1); j++) {
            char *t = lyn_to_cstr_alloc(list ? lyn_arr_get(list, j) : kv->val), *v = lyn_url_encode(t, strlen(t));
            lynbuf_appendf(&b, "%s%s=%s", b.len ? "&" : "", name, v);
            free(t); free(v);
        }
        free(name);
    }
    return lynbuf_steal(&b);
}

static bool token(const char *s) {
    for (const char *p = s; *p; p++) if (!isalnum((unsigned char)*p) && !strchr("!#$%&'*+-.^_`|~", *p)) return false;
    return *s != 0;
}

/* One line of the head; false: it would be more than one, or it is one that Lyn writes itself */
static bool put_header(LynBuf *b, const char *name, const char *value, char *why, size_t cap) {
    if (!token(name)) return no(why, cap, "\"%.60s\" can't be the name of a header", name);
    for (const char *p = value; *p; p++) if (((unsigned char)*p < ' ' && *p != '\t') || *p == 0x7f) return no(why, cap, "the header %.60s has a line break or a control character in it", name);
    lynbuf_appendf(b, "%s: %s\r\n", name, value);
    return true;
}

static bool mine(const char *name) {
    static const char *const OWN[] = {"Host", "Content-Length", "Transfer-Encoding", "Connection", "Expect", "TE", "Upgrade", NULL};
    for (int i = 0; OWN[i]; i++) if (lyn_strcasecmp(OWN[i], name) == 0) return true;
    return false;
}

typedef struct { const char *data; size_t len; const char *type; char *own; } Body;

/* The status, the headers and the body; false: it isn't whole */
static bool answer(LynConn *k, const char *method, size_t most, LynReply *out, char *why, size_t cap) {
    char line[8192];
    LynVal *h;
    size_t head;
    for (;;) { /* 100 Continue and 103 come before the answer */
        int minor;
        head = 0;
        if (!lyn_conn_line(k, line, sizeof(line))) return no(why, cap, "no answer: %s", lyn_conn_error(k));
        if (sscanf(line, "HTTP/1.%1d %3d", &minor, &out->status) != 2 || out->status < 100) { out->status = 0; return no(why, cap, "the answer isn't HTTP/1.1"); }
        h = lyn_obj();
        for (;;) {
            if (!lyn_conn_line(k, line, sizeof(line)) || (head += strlen(line)) > MOST_HEAD) { lyn_free(h); return no(why, cap, "the head of the answer is too long, or not whole"); }
            size_t n = strcspn(line, "\r\n");
            line[n] = '\0';
            if (!n) break;
            char *colon = strchr(line, ':');
            if (!colon || colon == line) continue;
            *colon = '\0';
            for (char *p = line; *p; p++) *p = (char)tolower((unsigned char)*p);
            char *v = lyn_trim_alloc(colon + 1);
            const char *was = lyn_obj_get_str(h, line, NULL);
            if (was) { /* twice: Set-Cookie on lines of their own, any other as a list */
                LynBuf b;
                lynbuf_init(&b);
                lynbuf_appendf(&b, "%s%s%s", was, strcmp(line, "set-cookie") == 0 ? "\n" : ", ", v);
                lyn_obj_set_str(h, line, b.data);
                lynbuf_free(&b);
            } else lyn_obj_set_str(h, line, v);
            free(v);
        }
        if (out->status >= 200 || out->status == 101) break;
        lyn_free(h);
    }
    out->headers = h;
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    bool ok = true;
    const char *te = lyn_obj_get_str(h, "transfer-encoding", ""), *cl = lyn_obj_get_str(h, "content-length", NULL);
    if (strcmp(method, "HEAD") == 0 || out->status == 204 || out->status == 304) {}
    else if (*te) {
        if (lyn_strcasecmp(te, "chunked") != 0) ok = no(why, cap, "the answer is written as \"%.40s\", which Lyn can't read", te);
        while (ok) {
            char *e;
            if (!lyn_conn_line(k, line, sizeof(line))) { ok = no(why, cap, "the answer isn't whole: %s", lyn_conn_error(k)); break; }
            unsigned long long n = strtoull(line, &e, 16);
            if (!isxdigit((unsigned char)line[0]) || (*e && !strchr(";\r\n \t", *e))) { ok = no(why, cap, "the answer isn't whole"); break; }
            if (!n) { do ok = lyn_conn_line(k, line, sizeof(line)); while (ok && line[strcspn(line, "\r\n")] && line[0] != '\r' && line[0] != '\n'); ok = true; break; }
            if (n > most || b.len + n > most) { ok = no(why, cap, "the answer has more than %zu bytes (" LYN_SAY_MOST ")", most); break; }
            lynbuf_reserve(&b, (size_t)n + 1);
            if (!lyn_conn_read_all(k, b.data + b.len, (size_t)n) || !lyn_conn_line(k, line, sizeof(line))) { ok = no(why, cap, "the answer isn't whole: %s", lyn_conn_error(k)); break; }
            b.len += (size_t)n;
            b.data[b.len] = '\0';
        }
    } else if (cl) {
        char *e;
        unsigned long long n = strtoull(cl, &e, 10);
        if (!isdigit((unsigned char)*cl) || *e) ok = no(why, cap, "the answer has the length \"%.40s\"", cl);
        else if (n > most) ok = no(why, cap, "the answer has more than %zu bytes (" LYN_SAY_MOST ")", most);
        else {
            lynbuf_reserve(&b, (size_t)n + 1);
            ok = lyn_conn_read_all(k, b.data, (size_t)n) || no(why, cap, "the answer isn't whole: %s", lyn_conn_error(k));
            if (ok) { b.len = (size_t)n; b.data[n] = '\0'; }
        }
    } else for (;;) {
        char part[8192];
        ssize_t n = lyn_conn_read(k, part, sizeof(part));
        if (n < 0) ok = no(why, cap, "the answer isn't whole: %s", lyn_conn_error(k));
        else if (b.len + (size_t)n > most) ok = no(why, cap, "the answer has more than %zu bytes (" LYN_SAY_MOST ")", most);
        if (n <= 0 || !ok) break;
        lynbuf_append(&b, part, (size_t)n);
    }
    out->len = b.len;
    out->body = lynbuf_steal(&b);
    return ok;
}

/* ---------------- For tests ---------------- */

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static LynVal *g_fakes, *g_sent;

static bool faked(const char *method, const char *url, const LynVal *headers, const Body *body, LynReply *out, char *why, size_t cap, bool *was) {
    pthread_mutex_lock(&g_mu);
    *was = g_fakes != NULL;
    const LynVal *hit = NULL;
    if (*was) {
        LynVal *o = lyn_obj();
        lyn_obj_set_str(o, "method", method);
        lyn_obj_set_str(o, "url", url);
        lyn_obj_set(o, "headers", headers ? lyn_clone(headers) : lyn_obj());
        lyn_obj_set(o, "body", lyn_strn(body->data ? body->data : "", body->len));
        lyn_arr_push(g_sent, o);
        size_t most = 0; /* the longest beginning, and of two the later one */
        for (size_t i = 0; i < lyn_arr_len(g_fakes); i++) {
            const LynVal *f = lyn_arr_get(g_fakes, i);
            const char *u = lyn_obj_get_str(f, "url", "");
            if (strncmp(url, u, strlen(u)) == 0 && strlen(u) >= most) { hit = f; most = strlen(u); }
        }
    }
    if (hit) {
        out->status = (int)lyn_obj_get_int(hit, "status", 200);
        out->body = lyn_strdup(lyn_obj_get_str(hit, "body", ""));
        out->len = strlen(out->body);
        out->headers = lyn_obj();
        out->url = lyn_strdup(url);
        const char c = *(out->body + strspn(out->body, " \n"));
        lyn_obj_set_str(out->headers, "content-type", c == '{' || c == '[' ? "application/json" : "text/plain");
    }
    pthread_mutex_unlock(&g_mu);
    return hit || (*was && no(why, cap, "no " LYN_SAY_HTTP_FAKE " for %.300s", url));
}

void http_fake(const char *url, int status, const char *body) {
    pthread_mutex_lock(&g_mu);
    if (!g_fakes) { g_fakes = lyn_arr(); g_sent = lyn_arr(); }
    LynVal *f = lyn_obj();
    lyn_obj_set_str(f, "url", url ? url : "");
    lyn_obj_set_int(f, "status", status);
    lyn_obj_set_str(f, "body", body ? body : "");
    lyn_arr_push(g_fakes, f);
    pthread_mutex_unlock(&g_mu);
}

LynVal *http_sent(void) {
    pthread_mutex_lock(&g_mu);
    LynVal *all = g_sent ? lyn_clone(g_sent) : lyn_arr();
    pthread_mutex_unlock(&g_mu);
    return lyn_p(all);
}

void http_fake_end(void) {
    pthread_mutex_lock(&g_mu);
    lyn_free(g_fakes);
    lyn_free(g_sent);
    g_fakes = g_sent = NULL;
    pthread_mutex_unlock(&g_mu);
}

/* ---------------- A request ---------------- */

void lyn_http_reply_free(LynReply *r) {
    free((char *)(uintptr_t)r->body);
    free((char *)(uintptr_t)r->url);
    lyn_free(r->headers);
    memset(r, 0, sizeof(*r));
}

/* One of them, without its redirects. away: it left the first server, so what signs in stays behind */
static bool once(const char *url, const Url *u, const char *method, const LynCall *c, const Body *body, bool away, bool public_only, int ms, LynReply *out, char *why, size_t cap) {
    LynBuf b;
    lynbuf_init(&b);
    bool v6 = strchr(u->host, ':') != NULL, ok = true, agent = false, accept = false, was = false;
    lynbuf_appendf(&b, "%s %s HTTP/1.1\r\nHost: %s%s%s", method, u->path, v6 ? "[" : "", u->host, v6 ? "]" : "");
    if (u->port != (u->tls ? 443 : 80)) lynbuf_appendf(&b, ":%d", u->port);
    lynbuf_puts(&b, "\r\nConnection: close\r\n");
    LynBuf basic;
    lynbuf_init(&basic);
    if (!away && c->bearer) { lynbuf_appendf(&basic, "Bearer %s", c->bearer); ok = put_header(&b, "Authorization", basic.data, why, cap); }
    else if (!away && c->user) {
        lynbuf_appendf(&basic, "%s:%s", c->user, c->password ? c->password : "");
        char *enc = lyn_b64_encode((const uint8_t *)basic.data, basic.len, false);
        lynbuf_appendf(&b, "Authorization: Basic %s\r\n", enc);
        free(enc);
    }
    if (basic.data) memset(basic.data, 0, basic.len);
    lynbuf_free(&basic);
    bool type = false;
    for (size_t i = 0; ok && c->headers && c->headers->type == LYN_OBJ && i < c->headers->u.o.len; i++) {
        const char *name = c->headers->u.o.entries[i].key;
        if (mine(name)) { ok = no(why, cap, "the header %.60s is written by Lyn", name); break; }
        if (away && lyn_strcasecmp(name, "Accept") != 0 && lyn_strcasecmp(name, "Accept-Language") != 0 && lyn_strcasecmp(name, "User-Agent") != 0 && lyn_strcasecmp(name, "Content-Type") != 0) continue; /* a key may be in any of them */
        agent = agent || lyn_strcasecmp(name, "User-Agent") == 0;
        accept = accept || lyn_strcasecmp(name, "Accept") == 0;
        type = type || lyn_strcasecmp(name, "Content-Type") == 0;
        char *v = lyn_to_cstr_alloc(c->headers->u.o.entries[i].val);
        ok = put_header(&b, name, v, why, cap);
        free(v);
    }
    if (ok && !agent) lynbuf_puts(&b, "User-Agent: Lyn\r\n");
    if (ok && !accept) lynbuf_puts(&b, "Accept: */*\r\n");
    if (ok && body->data && body->type && !type) ok = put_header(&b, "Content-Type", body->type, why, cap);
    if (body->data || (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0)) lynbuf_appendf(&b, "Content-Length: %zu\r\n", body->len);
    lynbuf_puts(&b, "\r\n");
    if (ok) ok = faked(method, url, c->headers, body, out, why, cap, &was); else was = true;
    if (!was) {
        LynConn *k = lyn_conn_open(u->host, u->port, ms, public_only, why, cap);
        ok = k && (!u->tls || lyn_conn_tls(k, u->host, c->ca_file, true, why, cap));
        if (ok) {
            /* A server may answer, and close, before it has read all: its answer is what counts */
            out->reached = true;
            bool sent = lyn_conn_write(k, b.data, b.len) && (!body->len || lyn_conn_write(k, body->data, body->len));
            char half[300];
            snprintf(half, sizeof(half), "%.290s", lyn_conn_error(k));
            ok = answer(k, method, c->most ? c->most : 10 * 1024 * 1024, out, why, cap);
            if (!ok && !sent && !out->status) no(why, cap, "it couldn't be sent: %s", half);
        }
        lyn_conn_close(k);
    }
    if (b.data) memset(b.data, 0, b.len);
    lynbuf_free(&b);
    return ok;
}

/* Where a redirect leads, as a whole address */
static char *join(const Url *u, const char *to) {
    LynBuf b;
    lynbuf_init(&b);
    const char *scheme = u->tls ? "https" : "http";
    bool v6 = strchr(u->host, ':') != NULL;
    if (strstr(to, "://") && strcspn(to, ":") < strcspn(to, "/?#")) lynbuf_puts(&b, to);
    else if (strncmp(to, "//", 2) == 0) lynbuf_appendf(&b, "%s:%s", scheme, to);
    else {
        lynbuf_appendf(&b, "%s://%s%s%s:%d", scheme, v6 ? "[" : "", u->host, v6 ? "]" : "", u->port);
        size_t q = strcspn(u->path, "?"), dir = q;
        while (dir && u->path[dir - 1] != '/') dir--;
        if (*to == '?') lynbuf_append(&b, u->path, q);
        else if (*to != '/') lynbuf_append(&b, u->path, dir);
        lynbuf_puts(&b, to);
    }
    return lynbuf_steal(&b);
}

bool lyn_http_call(const char *url, const LynCall *c, LynReply *out, char *why, size_t cap) {
    memset(out, 0, sizeof(*out));
    why[0] = '\0';
    Body body = {c->body, c->body ? (c->len ? c->len : strlen(c->body)) : 0, c->type, NULL};
    if (c->json) { body.own = lyn_json_stringify(c->json); body.type = c->type ? c->type : "application/json"; }
    else if (c->form) { body.own = lyn_form_encode(c->form); body.type = "application/x-www-form-urlencoded"; }
    if (body.own) { body.data = body.own; body.len = strlen(body.own); }
    char method[24];
    snprintf(method, sizeof(method), "%s", c->method ? c->method : body.data ? "POST" : "GET");
    bool ok = token(method) || no(why, cap, "\"%.20s\" isn't a method", method);
    char *at = lyn_strdup(url ? url : "");
    if (c->query) {
        char *q = lyn_form_encode(c->query);
        size_t n = strcspn(at, "#");
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_append(&b, at, n);
        if (*q) lynbuf_appendf(&b, "%s%s", memchr(at, '?', n) ? "&" : "?", q);
        free(q); free(at);
        at = lynbuf_steal(&b);
    }
    double seconds = c->timeout > 0 ? c->timeout : 10;
    int ms = seconds > 3600 ? 3600000 : (int)(seconds * 1000);
    Url first = {0}, u = {0};
    if (ok) ok = parse(at, &first, why, cap) && parse(at, &u, why, cap);
    for (int n = 0; ok; n++) {
        bool away = strcmp(u.host, first.host) != 0 || u.port != first.port || u.tls != first.tls;
        lyn_http_reply_free(out);
        ok = once(at, &u, method, c, &body, away, c->public_only || (away && !c->to_private), ms, out, why, cap);
        const char *to = ok ? lyn_obj_get_str(out->headers, "location", "") : "";
        int s = out->status;
        if (!ok || c->no_redirects || !*to || !(s == 301 || s == 302 || s == 303 || s == 307 || s == 308)) break;
        if (n == MOST_REDIRECTS) { ok = no(why, cap, "more than %d redirects", MOST_REDIRECTS); break; }
        char *next = join(&u, to);
        Url v = {0};
        ok = parse(next, &v, why, cap);
        if (ok && u.tls && !v.tls) ok = no(why, cap, "it redirects from https to http");
        free(u.path);
        u = v;
        free(at);
        at = next;
        if (s == 303 || (s <= 302 && strcmp(method, "POST") == 0)) { if (strcmp(method, "HEAD") != 0) strcpy(method, "GET"); body.data = NULL; body.len = 0; }
    }
    free(u.path);
    free(first.path);
    free(body.own);
    if (!ok) { bool there = out->reached; lyn_http_reply_free(out); out->reached = there; free(at); }
    else { free((char *)(uintptr_t)out->url); out->url = at; }
    return ok;
}

/* ---------------- For the app ---------------- */

LynReply *http_send(const char *url, LynCall c) {
    LynReply *r = (LynReply *)calloc(1, sizeof(LynReply));
    lyn_pstr((char *)r);
    char why[600];
    if (lyn_http_call(url, &c, r, why, sizeof(why))) {
        lyn_pstr((char *)(uintptr_t)r->body);
        lyn_pstr((char *)(uintptr_t)r->url);
        lyn_p(r->headers);
        r->error = "";
        return r;
    }
    /* The address up to its ?: a key may stand behind it */
    fprintf(stderr, "[lyn] http: %.*s: %s\n", (int)strcspn(url ? url : "", "?#"), url ? url : "", why);
    r->body = "";
    r->headers = lyn_p(lyn_obj());
    r->url = url ? lyn_pstr(lyn_strdup(url)) : "";
    r->error = lyn_pstr(lyn_strdup(why));
    return r;
}

LynReply *http_get(const char *url) { return http_send(url, (LynCall){0}); }
bool http_ok(const LynReply *r) { return r && r->status >= 200 && r->status < 300; }
LynVal *http_json(const LynReply *r) { return r && r->len ? lyn_p(lyn_json_parse_ex(r->body, r->len, r->len + 1, 64, NULL, 0)) : NULL; }

const char *http_header(const LynReply *r, const char *name) {
    for (size_t i = 0; r && r->headers && i < r->headers->u.o.len; i++) if (lyn_strcasecmp(r->headers->u.o.entries[i].key, name) == 0) return lyn_as_str(r->headers->u.o.entries[i].val, "");
    return "";
}
