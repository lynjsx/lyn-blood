/* S3 with signature version 4 */
#define _POSIX_C_SOURCE 200809L
#include "lyn_s3.h"
#include "lyn_client.h"
#include "lyn_core.h"
#include "lyn_crypto.h"
#include "lyn_html.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

bool lyn_s3_settings(const LynEnv *env, LynS3 *s, char *why, size_t cap) {
    *s = (LynS3){.bucket = lyn_env_get(env, "S3_BUCKET", ""), .region = lyn_env_get(env, "S3_REGION", ""), .key = lyn_env_get(env, "S3_ACCESS_KEY", ""), .secret = lyn_env_get(env, "S3_SECRET_KEY", ""),
                 .endpoint = lyn_env_get(env, "S3_ENDPOINT", ""), .public_url = lyn_env_get(env, "S3_PUBLIC_URL", ""), .ca_file = lyn_env_get(env, "S3_CA_FILE", NULL),
                 .host_style = strcmp(lyn_env_get(env, "S3_PATH_STYLE", "true"), "false") == 0};
    const char *none = !*s->bucket ? "S3_BUCKET" : !*s->key ? "S3_ACCESS_KEY" : !*s->secret ? "S3_SECRET_KEY" : !*s->region && !*s->endpoint ? "S3_REGION" : NULL;
    if (none) { snprintf(why, cap, "STORAGE_DRIVER=s3 needs %s", none); return false; }
    if (!*s->region) s->region = "auto";
    return true;
}

/* The path of a file, the same rules as in the folder storage/ */
static bool path_ok(const char *p) {
    if (!p || !*p || *p == '/' || strlen(p) > 1000 || lyn_path_has_dotfile(p, strlen(p))) return false;
    for (const char *c = p; *c; c++) if ((unsigned char)*c < ' ' || *c == 0x7f || *c == '\\') return false;
    for (const char *c = p;; c++) {
        size_t n = strcspn(c, "/");
        if (!n || (n == 1 && *c == '.') || (n == 2 && c[0] == '.' && c[1] == '.')) return false;
        c += n;
        if (!*c) return true;
    }
}

static void put_encoded(LynBuf *b, const char *s, bool slashes) {
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("-_.~", c) || (slashes && c == '/')) lynbuf_putc(b, (char)c);
        else lynbuf_appendf(b, "%%%02X", c);
    }
}

typedef struct { char *base, *host, *path; } Place; /* "https://host", "host:9000", "/bucket/a%20b" */
static void place_free(Place *p) { free(p->base); free(p->host); free(p->path); }

static Place place(const LynS3 *s, const char *path) {
    LynBuf e, host, base, at;
    lynbuf_init(&e); lynbuf_init(&host); lynbuf_init(&base); lynbuf_init(&at);
    if (*s->endpoint) lynbuf_puts(&e, s->endpoint); else lynbuf_appendf(&e, "https://s3.%s.amazonaws.com", s->region);
    while (e.len && e.data[e.len - 1] == '/') e.data[--e.len] = '\0';
    const char *name = strstr(e.data, "://"), *port;
    name = name ? name + 3 : e.data;
    size_t scheme = (size_t)(name - e.data), hl = strcspn(name, "/");
    if (s->host_style) lynbuf_appendf(&host, "%s.", s->bucket);
    for (size_t i = 0; i < hl; i++) lynbuf_putc(&host, name[i] >= 'A' && name[i] <= 'Z' ? (char)(name[i] + 32) : name[i]);
    port = strrchr(host.data, ':');
    if (port && ((scheme == 8 && strcmp(port, ":443") == 0) || (scheme == 7 && strcmp(port, ":80") == 0))) { host.len = (size_t)(port - host.data); host.data[host.len] = '\0'; } /* as the client sends it */
    lynbuf_appendf(&base, "%.*s%s", (int)scheme, e.data, host.data);
    if (!s->host_style) { lynbuf_putc(&at, '/'); put_encoded(&at, s->bucket, false); }
    lynbuf_putc(&at, '/');
    if (path) put_encoded(&at, path, true);
    else if (!s->host_style) at.data[--at.len] = '\0';
    lynbuf_free(&e);
    return (Place){lynbuf_steal(&base), lynbuf_steal(&host), lynbuf_steal(&at)};
}

static void sign(const LynS3 *s, const char *date, const char *canonical, char scope[120], char sig[65]) {
    snprintf(scope, 120, "%.8s/%.60s/s3/aws4_request", date, s->region);
    char hash[65];
    lyn_sha256_hex((const uint8_t *)canonical, strlen(canonical), hash);
    LynBuf b, k;
    lynbuf_init(&b); lynbuf_init(&k);
    lynbuf_appendf(&b, "AWS4-HMAC-SHA256\n%s\n%s\n%s", date, scope, hash);
    lynbuf_appendf(&k, "AWS4%s", s->secret);
    uint8_t a[32], c[32];
    lyn_hmac_sha256((const uint8_t *)k.data, k.len, (const uint8_t *)date, 8, a);
    lyn_hmac_sha256(a, 32, (const uint8_t *)s->region, strlen(s->region), c);
    lyn_hmac_sha256(c, 32, (const uint8_t *)"s3", 2, a);
    lyn_hmac_sha256(a, 32, (const uint8_t *)"aws4_request", 12, c);
    lyn_hmac_sha256_hex(c, 32, (const uint8_t *)b.data, b.len, sig);
    memset(k.data, 0, k.len);
    lynbuf_free(&b); lynbuf_free(&k);
}

static void clock_of(int64_t now, char date[20]) {
    time_t t = now ? (time_t)now : time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(date, 20, "%Y%m%dT%H%M%SZ", &tm);
}

/* query: already in the order and the writing that the signature wants */
static bool call(const LynS3 *s, const char *method, const char *path, const char *query, const char *type, const void *data, size_t n, LynReply *r, char *why, size_t cap) {
    char date[20], hash[65], scope[120], sig[65];
    Place p = place(s, path);
    clock_of(0, date);
    lyn_sha256_hex((const uint8_t *)(data ? data : ""), n, hash);
    LynBuf c, url, auth;
    lynbuf_init(&c); lynbuf_init(&url); lynbuf_init(&auth);
    const char *names = type ? "content-type;host;x-amz-content-sha256;x-amz-date" : "host;x-amz-content-sha256;x-amz-date";
    lynbuf_appendf(&c, "%s\n%s\n%s\n", method, p.path, query ? query : "");
    if (type) lynbuf_appendf(&c, "content-type:%s\n", type);
    lynbuf_appendf(&c, "host:%s\nx-amz-content-sha256:%s\nx-amz-date:%s\n\n%s\n%s", p.host, hash, date, names, hash);
    sign(s, date, c.data, scope, sig);
    lynbuf_appendf(&auth, "AWS4-HMAC-SHA256 Credential=%s/%s, SignedHeaders=%s, Signature=%s", s->key, scope, names, sig);
    lynbuf_appendf(&url, "%s%s%s%s", p.base, p.path, query && *query ? "?" : "", query ? query : "");
    LynVal *h = lyn_obj();
    lyn_obj_set_str(h, "Authorization", auth.data);
    lyn_obj_set_str(h, "x-amz-content-sha256", hash);
    lyn_obj_set_str(h, "x-amz-date", date);
    LynCall how = {.method = method, .headers = h, .body = data ? (const char *)data : NULL, .len = n, .type = type, .timeout = 60, .most = 200 * 1024 * 1024, .no_redirects = true, .ca_file = s->ca_file};
    if (data && !n) how.body = "";
    bool ok = lyn_http_call(url.data, &how, r, why, cap);
    lyn_free(h);
    lynbuf_free(&c); lynbuf_free(&url); lynbuf_free(&auth);
    place_free(&p);
    return ok;
}

int lyn_s3_call(const LynS3 *s, const char *method, const char *path, const char *query, const char *type, const void *data, size_t n, char **out, size_t *len, char *why, size_t cap) {
    LynReply r;
    if (out) *out = NULL;
    if (!path_ok(path)) { snprintf(why, cap, "\"%.100s\" can't be the path of a file", path ? path : ""); return 0; }
    if (!call(s, method, path, query, type, data, n, &r, why, cap)) return 0;
    int status = r.status;
    if (status > 299 && status != 404) snprintf(why, cap, "S3 answered %d %.200s", status, r.body);
    if (len) *len = strcmp(method, "HEAD") == 0 ? (size_t)lyn_to_int(lyn_obj_get(r.headers, "content-length")) : r.len;
    if (out && status >= 200 && status < 300) { *out = (char *)(uintptr_t)r.body; r.body = NULL; }
    lyn_http_reply_free(&r);
    return status;
}

/* The text between <name> and </name>, from *at on; NULL: no more */
static char *tag(const char **at, const char *name) {
    char open[60], close[60];
    snprintf(open, sizeof(open), "<%s>", name);
    snprintf(close, sizeof(close), "</%s>", name);
    const char *a = strstr(*at, open), *b = a ? strstr(a, close) : NULL;
    if (!b) return NULL;
    a += strlen(open);
    *at = b + strlen(close);
    LynBuf t; /* &amp; and its like */
    lynbuf_init(&t);
    lynbuf_puts(&t, "");
    while (a < b) {
        static const struct { const char *is, *c; } E[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&#39;", "'"}, {"&#34;", "\""}};
        size_t i = 0, n = sizeof(E) / sizeof(*E);
        while (i < n && strncmp(a, E[i].is, strlen(E[i].is)) != 0) i++;
        if (i < n) { lynbuf_puts(&t, E[i].c); a += strlen(E[i].is); } else lynbuf_putc(&t, *a++);
    }
    return lynbuf_steal(&t);
}

static int by_name(const void *a, const void *b) { return strcmp(lyn_as_str(*(LynVal *const *)a, ""), lyn_as_str(*(LynVal *const *)b, "")); }

LynVal *lyn_s3_list(const LynS3 *s, const char *prefix, char *why, size_t cap) {
    LynVal *all = lyn_arr();
    char *next = NULL;
    for (int pages = 0; pages < 10000; pages++) {
        LynBuf q;
        LynReply r;
        lynbuf_init(&q);
        if (next) { lynbuf_puts(&q, "continuation-token="); put_encoded(&q, next, false); lynbuf_putc(&q, '&'); }
        lynbuf_puts(&q, "list-type=2");
        if (prefix && *prefix) { lynbuf_puts(&q, "&prefix="); put_encoded(&q, prefix, false); }
        bool ok = call(s, "GET", NULL, q.data, NULL, NULL, 0, &r, why, cap);
        lynbuf_free(&q);
        if (ok && r.status != 200) { snprintf(why, cap, "S3 answered %d %.200s", r.status, r.body); ok = false; }
        if (!ok) { free(next); lyn_http_reply_free(&r); lyn_free(all); return NULL; }
        const char *at = r.body, *whole = r.body;
        for (char *k; (k = tag(&at, "Key"));) { lyn_arr_push(all, lyn_str(k)); free(k); }
        char *more = tag(&whole, "IsTruncated"), *was = next;
        whole = r.body;
        next = more && strcmp(more, "true") == 0 ? tag(&whole, "NextContinuationToken") : NULL;
        bool same = next && was && strcmp(next, was) == 0; /* it would go on without end */
        free(more); free(was);
        lyn_http_reply_free(&r);
        if (!next || same) { free(next); break; }
    }
    if (lyn_arr_len(all)) qsort(all->u.a.items, lyn_arr_len(all), sizeof(LynVal *), by_name);
    return all;
}

char *lyn_s3_link(const LynS3 *s, const char *method, const char *path, int seconds, int64_t now) {
    if (!path_ok(path)) return NULL;
    char date[20], scope[120], sig[65];
    Place p = place(s, path);
    clock_of(now, date);
    if (seconds < 1) seconds = 300;
    if (seconds > 604800) seconds = 604800; /* a week is the most that S3 takes */
    LynBuf q, c, out;
    lynbuf_init(&q); lynbuf_init(&c); lynbuf_init(&out);
    lynbuf_puts(&q, "X-Amz-Algorithm=AWS4-HMAC-SHA256&X-Amz-Credential=");
    put_encoded(&q, s->key, false);
    lynbuf_appendf(&q, "%%2F%.8s%%2F", date);
    put_encoded(&q, s->region, false);
    lynbuf_appendf(&q, "%%2Fs3%%2Faws4_request&X-Amz-Date=%s&X-Amz-Expires=%d&X-Amz-SignedHeaders=host", date, seconds);
    lynbuf_appendf(&c, "%s\n%s\n%s\nhost:%s\n\nhost\nUNSIGNED-PAYLOAD", method, p.path, q.data, p.host);
    sign(s, date, c.data, scope, sig);
    lynbuf_appendf(&out, "%s%s?%s&X-Amz-Signature=%s", p.base, p.path, q.data, sig);
    lynbuf_free(&q); lynbuf_free(&c);
    place_free(&p);
    return lynbuf_steal(&out);
}

char *lyn_s3_url(const LynS3 *s, const char *path) {
    if (!path_ok(path)) return NULL;
    LynBuf b;
    lynbuf_init(&b);
    if (*s->public_url) {
        lynbuf_puts(&b, s->public_url);
        while (b.len && b.data[b.len - 1] == '/') b.data[--b.len] = '\0';
        lynbuf_putc(&b, '/');
        put_encoded(&b, path, true);
    } else {
        Place p = place(s, path);
        lynbuf_appendf(&b, "%s%s", p.base, p.path);
        place_free(&p);
    }
    return lynbuf_steal(&b);
}
