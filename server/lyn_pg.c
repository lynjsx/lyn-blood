/* PostgreSQL: its protocol 3, with every value apart from the statement, and sign-in with SCRAM-SHA-256 */
#define _POSIX_C_SOURCE 200809L
#include "lyn_remote.h"
#include "lyn_crypto.h"
#include "lyn_ascii.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MOST_MESSAGE = 256 * 1024 * 1024 };

static void put32(LynBuf *b, uint32_t n) { char x[4] = {(char)(n >> 24), (char)(n >> 16), (char)(n >> 8), (char)n}; lynbuf_append(b, x, 4); }
static void put16(LynBuf *b, unsigned n) { char x[2] = {(char)(n >> 8), (char)n}; lynbuf_append(b, x, 2); }
static uint32_t get32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void text0(LynBuf *b, const char *s) { lynbuf_append(b, s, strlen(s) + 1); }

/* A message: its length is written when it is whole */
static size_t begin(LynBuf *b, char type) { if (type) lynbuf_putc(b, type); put32(b, 0); return b->len - 4; }
static void finish(LynBuf *b, size_t at) {
    uint32_t n = (uint32_t)(b->len - at);
    b->data[at] = (char)(n >> 24); b->data[at + 1] = (char)(n >> 16); b->data[at + 2] = (char)(n >> 8); b->data[at + 3] = (char)n;
}
static bool sent(LynRemote *r, LynBuf *b) {
    bool ok = lyn_conn_write(r->c, b->data, b->len);
    lynbuf_free(b);
    return ok || lyn_remote_broken(r, NULL);
}

/* The next message (free *body); 0: there is none any more */
static char message(LynRemote *r, uint8_t **body, size_t *n) {
    uint8_t head[5];
    *body = NULL;
    if (!lyn_conn_read_all(r->c, head, 5)) { lyn_remote_broken(r, NULL); return 0; }
    uint32_t len = get32(head + 1);
    if (len < 4 || len > MOST_MESSAGE) { lyn_remote_broken(r, "a message of an impossible length"); return 0; }
    *n = len - 4;
    *body = (uint8_t *)malloc(*n + 1);
    if (!*body || !lyn_conn_read_all(r->c, *body, *n)) { free(*body); *body = NULL; lyn_remote_broken(r, NULL); return 0; }
    (*body)[*n] = 0; /* (whatever is read as text ends here at the latest) */
    return (char)head[0];
}

/* What an error says. Its DETAIL names values of rows, so it isn't passed on. */
static void say(LynRemote *r, const uint8_t *body, size_t n) {
    const char *text = "", *code = "";
    for (size_t i = 0; i < n && body[i];) {
        const char *v = (const char *)body + i + 1;
        if (body[i] == 'M') text = v;
        if (body[i] == 'C') code = v;
        i += strlen(v) + 2;
    }
    lyn_remote_fail(r, "%.430s (%.10s)", text, code);
}

/* ---------------- Sign-in ---------------- */

static bool scram(LynRemote *r, const uint8_t *list, size_t n) {
    bool there = false;
    for (size_t i = 0; i < n && list[i]; i += strlen((const char *)list + i) + 1) there = there || strcmp((const char *)list + i, "SCRAM-SHA-256") == 0;
    if (!there) return lyn_remote_fail(r, "The database server offers no sign-in that Lyn knows");
    char *nonce = lyn_random_hex(18), first[80];
    snprintf(first, sizeof(first), "n=,r=%s", nonce);
    LynBuf b;
    lynbuf_init(&b);
    size_t at = begin(&b, 'p');
    text0(&b, "SCRAM-SHA-256");
    put32(&b, (uint32_t)strlen(first) + 3);
    lynbuf_puts(&b, "n,,");
    lynbuf_puts(&b, first);
    finish(&b, at);
    uint8_t *body = NULL, *salt = NULL;
    bool ok = sent(r, &b);
    char type = ok ? message(r, &body, &n) : 0;
    ok = false;
    if (!type) goto out;
    if (type == 'E') { say(r, body, n); goto out; }
    if (type != 'R' || n < 4 || get32(body) != 11) { lyn_remote_broken(r, "sign-in"); goto out; }
    {
        const char *server = (const char *)body + 4, *s = strstr(server, ",s="), *it = strstr(server, ",i=");
        size_t salt_len = 0;
        long rounds = it ? strtol(it + 3, NULL, 10) : 0;
        if (strncmp(server, "r=", 2) != 0 || strncmp(server + 2, nonce, strlen(nonce)) != 0 || !s || rounds < 1 || rounds > 10000000) { lyn_remote_broken(r, "sign-in"); goto out; }
        char *salt64 = lyn_strndup(s + 3, strcspn(s + 3, ","));
        salt = lyn_b64_decode(salt64, &salt_len);
        free(salt64);
        if (!salt || !salt_len) { lyn_remote_broken(r, "sign-in"); goto out; }
        uint8_t salted[32], key[32], stored[32], sign[32], proof[32], server_key[32], expect[32];
        lyn_pbkdf2_sha256((const uint8_t *)r->password, strlen(r->password), salt, salt_len, (uint32_t)rounds, salted, 32);
        lyn_hmac_sha256(salted, 32, (const uint8_t *)"Client Key", 10, key);
        lyn_sha256(key, 32, stored);
        LynBuf all;
        lynbuf_init(&all);
        lynbuf_appendf(&all, "%s,%s,c=biws,r=%.*s", first, server, (int)strcspn(server + 2, ","), server + 2);
        lyn_hmac_sha256(stored, 32, (const uint8_t *)all.data, all.len, sign);
        for (int i = 0; i < 32; i++) proof[i] = key[i] ^ sign[i];
        lyn_hmac_sha256(salted, 32, (const uint8_t *)"Server Key", 10, server_key);
        lyn_hmac_sha256(server_key, 32, (const uint8_t *)all.data, all.len, expect);
        lynbuf_free(&all);
        char *p64 = lyn_b64_encode(proof, 32, false);
        lynbuf_init(&b);
        at = begin(&b, 'p');
        lynbuf_appendf(&b, "c=biws,r=%.*s,p=%s", (int)strcspn(server + 2, ","), server + 2, p64);
        finish(&b, at);
        free(p64);
        free(body);
        body = NULL;
        if (!sent(r, &b) || !(type = message(r, &body, &n))) goto out;
        if (type == 'E') { say(r, body, n); goto out; }
        /* and the server shows that it knows the password, too */
        size_t got = 0;
        uint8_t *v = type == 'R' && n > 6 && get32(body) == 12 && memcmp(body + 4, "v=", 2) == 0 ? lyn_b64_decode((const char *)body + 6, &got) : NULL;
        ok = v && lyn_ct_equal(v, got, expect, 32);
        free(v);
        if (!ok) lyn_remote_broken(r, "the server didn't show that it knows this password");
    }
out:
    free(salt);
    free(body);
    free(nonce);
    return ok;
}

bool lyn_pg_sign_in(LynRemote *r) {
    LynBuf b;
    if (r->tls) {
        char yes = 0;
        lynbuf_init(&b);
        put32(&b, 8);
        put32(&b, 80877103);
        if (!sent(r, &b) || !lyn_conn_read_all(r->c, &yes, 1)) return lyn_remote_broken(r, NULL);
        if (yes != 'S') return lyn_remote_fail(r, "The database server %s has no TLS. On a network that nobody else is on, sslmode=disable in the address goes without", r->host);
        if (lyn_conn_pending(r->c)) return lyn_remote_broken(r, "something came before TLS"); /* put in by somebody in between */
        if (!lyn_conn_tls(r->c, r->host, r->ca && *r->ca ? r->ca : NULL, r->tls == 1, r->why, sizeof(r->why))) return false;
    }
    lynbuf_init(&b);
    size_t at = begin(&b, 0);
    put32(&b, 196608);
    const char *const SAYS[][2] = {{"user", r->user}, {"database", r->name}, {"client_encoding", "UTF8"}, {"TimeZone", "UTC"}, {"DateStyle", "ISO, YMD"}, {"application_name", "lyn"}, {NULL, NULL}};
    for (int i = 0; SAYS[i][0]; i++) { text0(&b, SAYS[i][0]); text0(&b, SAYS[i][1]); }
    lynbuf_putc(&b, '\0');
    finish(&b, at);
    if (!sent(r, &b)) return false;
    for (;;) {
        uint8_t *body;
        size_t n = 0;
        char type = message(r, &body, &n);
        if (!type) return false;
        bool ok = true, ready = type == 'Z';
        if (type == 'E') { say(r, body, n); ok = false; }
        else if (type == 'K' && n >= 4) r->number = get32(body);
        else if (type == 'R') {
            uint32_t how = n >= 4 ? get32(body) : 99;
            if (how == 10) ok = scram(r, body + 4, n - 4);
            else if (how == 3 && lyn_conn_is_tls(r->c) && r->tls == 1) { /* the password itself, and only to a server that is the right one */
                lynbuf_init(&b);
                at = begin(&b, 'p');
                text0(&b, r->password);
                finish(&b, at);
                ok = sent(r, &b);
            } else if (how != 0) ok = lyn_remote_fail(r, how == 5 ? "The database server asks for the password as MD5, which Lyn doesn't do. Set password_encryption = 'scram-sha-256' there, and the password again"
                                                                  : "The database server asks for a sign-in that Lyn doesn't do (%u)", (unsigned)how);
        }
        free(body);
        if (!ok) return false;
        if (ready) return true;
    }
}

void lyn_pg_bye(LynRemote *r) { lyn_conn_write(r->c, "X\0\0\0\4", 5); }

/* ---------------- Statements ---------------- */

static LynVal *value(uint32_t type, const char *s, size_t n) {
    char room[64];
    switch (type) {
        case 16: return lyn_bool(n && *s == 't');
        case 20: case 21: case 23: case 26: case 1700: return lyn_remote_number(s, n);
        case 700: case 701: snprintf(room, sizeof(room), "%.*s", (int)(n < 60 ? n : 60), s); return lyn_double(strtod(room, NULL));
        case 17: /* bytea: \x and hex */
            if (n >= 2 && s[0] == '\\' && s[1] == 'x') {
                char *out = (char *)malloc(n / 2 + 1), *hex = lyn_strndup(s + 2, n - 2);
                size_t len = 0;
                LynVal *v = lyn_hex_decode(hex, (uint8_t *)out, n / 2, &len) ? lyn_bytes(out, len) : lyn_strn(s, n);
                free(out);
                free(hex);
                return v;
            }
    }
    return lyn_strn(s, n);
}

/* The answers up to "ready for the next one" */
static bool answers(LynRemote *r, bool commit, LynVal *rows, int64_t *changed) {
    LynVal *names = lyn_arr();
    uint32_t *types = NULL;
    size_t cols = 0;
    bool ok = true;
    for (;;) {
        uint8_t *body;
        size_t n = 0;
        char type = message(r, &body, &n);
        if (!type) { ok = false; break; }
        const uint8_t *p = body, *end = body + n;
        bool ready = false;
        if (type == 'E') { if (ok) say(r, body, n); ok = false; }
        else if (type == 'T' && n >= 2) {
            lyn_free(names);
            names = lyn_arr();
            cols = ((size_t)p[0] << 8) | p[1];
            types = (uint32_t *)realloc(types, (cols + 1) * sizeof(*types));
            p += 2;
            for (size_t i = 0; i < cols; i++) {
                size_t len = strnlen((const char *)p, (size_t)(end - p));
                if ((size_t)(end - p) < len + 19) { cols = i; break; }
                lyn_arr_push(names, lyn_strn((const char *)p, len));
                p += len + 1;
                types[i] = get32(p + 6);
                p += 18;
            }
        } else if (type == 'D' && rows && n >= 2) {
            LynVal *row = lyn_obj();
            size_t of = ((size_t)p[0] << 8) | p[1];
            p += 2;
            for (size_t i = 0; i < of && i < cols && end - p >= 4; i++) {
                uint32_t len = get32(p);
                p += 4;
                const char *name = lyn_as_str(lyn_arr_get(names, i), "");
                if (len == 0xffffffffu) { lyn_obj_set(row, name, lyn_null()); continue; }
                if (len > (size_t)(end - p)) break;
                lyn_obj_set(row, name, value(types[i], (const char *)p, len));
                p += len;
            }
            lyn_arr_push(rows, row);
        } else if (type == 'C') { /* INSERT 0 1, UPDATE 3, SELECT 2 */
            const char *tag = (const char *)body, *last = strrchr(tag, ' ');
            if (last && strncmp(tag, "SELECT", 6) != 0) *changed += strtoll(last + 1, NULL, 10);
            if (commit && strcmp(tag, "ROLLBACK") == 0) ok = lyn_remote_fail(r, "A statement of this transaction had failed, so nothing of it was kept");
        } else if (type == 'G') { /* COPY ... FROM STDIN: there is nothing to read here */
            LynBuf b;
            lynbuf_init(&b);
            size_t at = begin(&b, 'f');
            text0(&b, "COPY from the app isn't possible here");
            finish(&b, at);
            at = begin(&b, 'S'); /* (in the extended protocol the server waits for it after an error) */
            finish(&b, at);
            if (!sent(r, &b)) ok = false;
            r->off = true; /* one "ready" more than was asked for may come */
        } else if (type == 'Z' && n >= 1) { r->open = *body != 'I'; r->failed = *body == 'E'; ready = true; }
        free(body);
        if (ready || r->off) break;
    }
    lyn_free(names);
    free(types);
    return ok && !r->off;
}

bool lyn_pg_run(LynRemote *r, const char *sql, const LynVal *params, bool rows, LynDone *done) {
    size_t count = lyn_arr_len(params);
    if (count > 65535) return lyn_remote_fail(r, "A statement takes 65535 values at most");
    LynBuf b;
    lynbuf_init(&b);
    size_t at = begin(&b, 'P');
    text0(&b, "");
    text0(&b, sql);
    put16(&b, 0); /* the server finds out what each value is */
    finish(&b, at);
    at = begin(&b, 'B');
    text0(&b, "");
    text0(&b, "");
    put16(&b, 0);
    put16(&b, (unsigned)count);
    for (size_t i = 0; i < count; i++) {
        const LynVal *v = lyn_arr_get(params, i);
        if (!v || v->type == LYN_NULL) { put32(&b, 0xffffffffu); continue; }
        size_t n = 0;
        if (v->type == LYN_STR && v->own & LYN_BYTES) { /* as the server writes them: \x and hex */
            char *hex = lyn_hex_encode((const uint8_t *)v->u.s.ptr, v->u.s.len);
            put32(&b, (uint32_t)(v->u.s.len * 2 + 2));
            lynbuf_append(&b, "\\x", 2);
            lynbuf_append(&b, hex, v->u.s.len * 2);
            free(hex);
            continue;
        }
        char *s = lyn_remote_text(v, &n);
        put32(&b, (uint32_t)n);
        lynbuf_append(&b, s, n);
        free(s);
    }
    put16(&b, 0);
    finish(&b, at);
    at = begin(&b, 'D');
    lynbuf_putc(&b, 'P');
    text0(&b, "");
    finish(&b, at);
    at = begin(&b, 'E');
    text0(&b, "");
    put32(&b, 0);
    finish(&b, at);
    at = begin(&b, 'S');
    finish(&b, at);
    if (b.len > MOST_MESSAGE) { lynbuf_free(&b); return lyn_remote_fail(r, "A statement with its values takes 256 MB at most"); }
    if (!sent(r, &b)) return false;
    while (*sql == ' ' || *sql == '\n' || *sql == '\t') sql++;
    bool commit = lyn_strncasecmp(sql, "COMMIT", 6) == 0 || lyn_strncasecmp(sql, "END", 3) == 0;
    return answers(r, commit, rows ? done->rows : NULL, &done->changed);
}

bool lyn_pg_script(LynRemote *r, const char *sql, int64_t *changed) {
    LynBuf b;
    lynbuf_init(&b);
    size_t at = begin(&b, 'Q');
    text0(&b, sql);
    finish(&b, at);
    return sent(r, &b) && answers(r, false, NULL, changed);
}
