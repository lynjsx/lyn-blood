/* MySQL and MariaDB: their protocol, with every value apart from the statement; sign-in with caching_sha2_password and
 * mysql_native_password */
#define _POSIX_C_SOURCE 200809L
#include "lyn_remote.h"
#include "lyn_crypto.h"
#include "lyn_ascii.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MOST_ANSWER = 256 * 1024 * 1024, WHOLE = 0xffffff };
enum { LONG_PASSWORD = 1, FOUND_ROWS = 2, LONG_FLAG = 4, WITH_DB = 8, PROTOCOL_41 = 0x200, TLS = 0x800, TRANSACTIONS = 0x2000, SECURE = 0x8000, PLUGIN = 0x80000 };

/* ---------------- Packets ---------------- */

typedef struct { uint8_t *data; size_t n, at; bool short_; } Packet; /* short_: it ended before what was read from it */

static bool send_packet(LynRemote *r, const char *data, size_t n) {
    for (;;) { /* one that is longer than 16 MB goes in parts, and one that isn't shorter than that ends with an empty one */
        size_t part = n < WHOLE ? n : WHOLE;
        uint8_t head[4] = {(uint8_t)part, (uint8_t)(part >> 8), (uint8_t)(part >> 16), r->seq++};
        LynBuf b;
        lynbuf_init_cap(&b, part + 5);
        lynbuf_append(&b, (char *)head, 4);
        lynbuf_append(&b, data, part);
        bool ok = lyn_conn_write(r->c, b.data, b.len);
        lynbuf_free(&b);
        if (!ok) return lyn_remote_broken(r, NULL);
        data += part;
        n -= part;
        if (part < WHOLE) return true;
    }
}

static bool read_packet(LynRemote *r, Packet *p) {
    memset(p, 0, sizeof(*p));
    for (;;) {
        uint8_t head[4];
        if (!lyn_conn_read_all(r->c, head, 4)) { free(p->data); p->data = NULL; return lyn_remote_broken(r, NULL); }
        size_t n = (size_t)head[0] | ((size_t)head[1] << 8) | ((size_t)head[2] << 16);
        r->seq = (uint8_t)(head[3] + 1);
        uint8_t *more = p->n + n <= MOST_ANSWER ? (uint8_t *)realloc(p->data, p->n + n + 1) : NULL;
        if (more) p->data = more;
        if (!more || !lyn_conn_read_all(r->c, p->data + p->n, n)) { free(p->data); p->data = NULL; return lyn_remote_broken(r, more ? NULL : "a row of more than 256 MB"); }
        p->n += n;
        p->data[p->n] = 0;
        if (n < WHOLE) return true;
    }
}

/* The next n bytes as a number: of more than 8, which are only skipped, the first 8 */
static uint64_t bytes(Packet *p, size_t n) {
    uint64_t v = 0;
    if (p->n - p->at < n) { p->short_ = true; p->at = p->n; return 0; }
    for (size_t i = 0; i < n && i < 8; i++) v |= (uint64_t)p->data[p->at + i] << (8 * i);
    p->at += n;
    return v;
}
static uint64_t length(Packet *p) {
    uint64_t c = bytes(p, 1);
    return c < 251 ? c : c == 252 ? bytes(p, 2) : c == 253 ? bytes(p, 3) : c == 254 ? bytes(p, 8) : 0;
}
static const char *text(Packet *p, size_t *n) {
    uint64_t len = length(p);
    if (len > p->n - p->at) { p->short_ = true; *n = 0; return ""; }
    const char *s = (const char *)p->data + p->at;
    p->at += len;
    *n = (size_t)len;
    return s;
}

static bool say(LynRemote *r, Packet *p) { /* ff, the number, #, five signs, the text */
    p->at = 1;
    unsigned code = (unsigned)bytes(p, 2);
    if (p->at + 6 <= p->n && p->data[p->at] == '#') p->at += 6;
    r->code = code;
    return lyn_remote_fail(r, "%.430s (%u)", (const char *)p->data + p->at, code);
}

static void status(LynRemote *r, unsigned s) { r->open = (s & 1) != 0; }

static void ok_packet(LynRemote *r, Packet *p) {
    p->at = 1;
    r->changed = (int64_t)length(p);
    int64_t id = (int64_t)length(p);
    if (id) r->id = id;
    status(r, (unsigned)bytes(p, 2));
}

/* ---------------- Sign-in ---------------- */

static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

/* mysql_native_password is made of SHA-1; nothing else here is */
static void sha1(const uint8_t *data, size_t n, uint8_t out[20]) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    size_t all = ((n + 8) / 64 + 1) * 64;
    uint8_t *m = (uint8_t *)calloc(1, all);
    memcpy(m, data, n);
    m[n] = 0x80;
    for (int i = 0; i < 8; i++) m[all - 1 - i] = (uint8_t)(((uint64_t)n * 8) >> (8 * i));
    for (size_t at = 0; at < all; at += 64) {
        uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 16; i++) w[i] = ((uint32_t)m[at + i * 4] << 24) | ((uint32_t)m[at + i * 4 + 1] << 16) | ((uint32_t)m[at + i * 4 + 2] << 8) | m[at + i * 4 + 3];
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        for (int i = 0; i < 80; i++) {
            uint32_t f = i < 20 ? (b & c) | (~b & d) : i < 40 || i >= 60 ? b ^ c ^ d : (b & c) | (b & d) | (c & d);
            uint32_t k = i < 20 ? 0x5A827999 : i < 40 ? 0x6ED9EBA1 : i < 60 ? 0x8F1BBCDC : 0xCA62C1D6;
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    memset(m, 0, all);
    free(m);
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

/* What shows that the password is known, without saying it: its length, 0 for an empty one, -1 for a way that Lyn doesn't have */
static int proof(const char *plugin, const char *password, const uint8_t nonce[20], uint8_t out[32]) {
    size_t n = strlen(password);
    uint8_t a[32], b[32], mix[64];
    if (strcmp(plugin, "mysql_native_password") == 0) {
        if (!n) return 0;
        sha1((const uint8_t *)password, n, a);
        sha1(a, 20, b);
        memcpy(mix, nonce, 20);
        memcpy(mix + 20, b, 20);
        sha1(mix, 40, b);
        for (int i = 0; i < 20; i++) out[i] = a[i] ^ b[i];
        return 20;
    }
    if (strcmp(plugin, "caching_sha2_password") == 0) {
        if (!n) return 0;
        lyn_sha256((const uint8_t *)password, n, a);
        lyn_sha256(a, 32, mix);
        memcpy(mix + 32, nonce, 20);
        lyn_sha256(mix, 52, b);
        for (int i = 0; i < 32; i++) out[i] = a[i] ^ b[i];
        return 32;
    }
    return -1;
}

/* The server doesn't have the password at hand: it wants all of it, inside of TLS or for its own key only */
static bool whole_password(LynRemote *r, const uint8_t nonce[20]) {
    size_t n = strlen(r->password) + 1;
    if (lyn_conn_is_tls(r->c)) return send_packet(r, r->password, n);
    Packet p;
    if (!send_packet(r, "\2", 1) || !read_packet(r, &p)) return false;
    if (p.n && p.data[0] == 0xff) { say(r, &p); free(p.data); return false; }
    uint8_t *mixed = (uint8_t *)malloc(n), out[1024];
    for (size_t i = 0; i < n; i++) mixed[i] = (uint8_t)r->password[i] ^ nonce[i % 20];
    size_t len = p.n > 1 && p.data[0] == 1 ? lyn_rsa_encrypt((const char *)p.data + 1, mixed, n, out, sizeof(out)) : 0;
    free(mixed);
    free(p.data);
    if (!len) return lyn_remote_fail(r, "This sign-in to MySQL needs TLS or the OpenSSL 3 of this computer, and neither is there");
    return send_packet(r, (char *)out, len);
}

/* "name" is a name and || puts texts together, as in SQLite and PostgreSQL; too long a text is an error; times are UTC */
static bool settle(LynRemote *r) {
    LynDone d;
    return lyn_mysql_run(r, "SET SESSION sql_mode = CONCAT(@@sql_mode, ',ANSI_QUOTES,PIPES_AS_CONCAT,STRICT_ALL_TABLES'), time_zone = '+00:00'", NULL, false, &d);
}

bool lyn_mysql_sign_in(LynRemote *r) {
    Packet p;
    r->seq = 0;
    if (!read_packet(r, &p)) return false;
    if (p.n && p.data[0] == 0xff) { say(r, &p); free(p.data); return false; }
    if (bytes(&p, 1) != 10) { free(p.data); return lyn_remote_broken(r, "it isn't MySQL that answers"); }
    r->maria = strstr((const char *)p.data + p.at, "MariaDB") != NULL;
    p.at += strlen((const char *)p.data + p.at) + 1;
    r->number = (uint32_t)bytes(&p, 4);
    uint8_t nonce[20] = {0};
    for (int i = 0; i < 8; i++) nonce[i] = (uint8_t)bytes(&p, 1);
    bytes(&p, 1);
    uint32_t can = (uint32_t)bytes(&p, 2);
    bytes(&p, 3);
    can |= (uint32_t)bytes(&p, 2) << 16;
    bytes(&p, 11);
    for (int i = 8; i < 20; i++) nonce[i] = (uint8_t)bytes(&p, 1);
    bytes(&p, 1);
    char plugin[64];
    snprintf(plugin, sizeof(plugin), "%s", p.at < p.n ? (const char *)p.data + p.at : "");
    bool cut = p.short_;
    free(p.data);
    if (cut || !(can & PROTOCOL_41) || !(can & SECURE)) return lyn_remote_broken(r, "it isn't MySQL 8 or MariaDB that answers");

    uint32_t flags = LONG_PASSWORD | FOUND_ROWS | LONG_FLAG | WITH_DB | PROTOCOL_41 | TRANSACTIONS | SECURE | PLUGIN | (r->tls ? TLS : 0);
    char head[32] = {(char)flags, (char)(flags >> 8), (char)(flags >> 16), (char)(flags >> 24), 0, 0, 0, 4, 45}; /* packets up to 64 MB; utf8mb4 */
    if (r->tls) {
        if (!(can & TLS)) return lyn_remote_fail(r, "The database server %s has no TLS. On a network that nobody else is on, sslmode=disable in the address goes without", r->host);
        if (!send_packet(r, head, 32)) return false;
        if (lyn_conn_pending(r->c)) return lyn_remote_broken(r, "something came before TLS");
        if (!lyn_conn_tls(r->c, r->host, r->ca && *r->ca ? r->ca : NULL, r->tls == 1, r->why, sizeof(r->why))) return false;
    }
    uint8_t word[32];
    int len = proof(plugin, r->password, nonce, word);
    if (len < 0) { snprintf(plugin, sizeof(plugin), "%s", "caching_sha2_password"); len = proof(plugin, r->password, nonce, word); } /* the server says which one it wants */
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_append(&b, head, 32);
    lynbuf_append(&b, r->user, strlen(r->user) + 1);
    lynbuf_putc(&b, (char)len);
    lynbuf_append(&b, (char *)word, (size_t)len);
    lynbuf_append(&b, r->name, strlen(r->name) + 1);
    lynbuf_append(&b, plugin, strlen(plugin) + 1);
    bool ok = send_packet(r, b.data, b.len);
    lynbuf_free(&b);
    for (int turn = 0; ok && turn < 8; turn++) {
        if (!read_packet(r, &p)) return false;
        uint8_t is = p.n ? p.data[0] : 0xff;
        if (is == 0) { ok_packet(r, &p); free(p.data); break; }
        if (is == 0xff) ok = say(r, &p);
        else if (is == 0xfe && p.n > 1) { /* another way than the one that was tried */
            snprintf(plugin, sizeof(plugin), "%s", (const char *)p.data + 1);
            size_t at = strlen((const char *)p.data + 1) + 2;
            if (p.n >= at + 20) memcpy(nonce, p.data + at, 20);
            len = proof(plugin, r->password, nonce, word);
            ok = len < 0 ? lyn_remote_fail(r, "This user signs in with %.60s, which Lyn doesn't do. caching_sha2_password (MySQL) and mysql_native_password (MariaDB) work", plugin)
                         : send_packet(r, (char *)word, (size_t)len);
        } else if (is == 1 && p.n > 1 && p.data[1] == 4 && strcmp(plugin, "caching_sha2_password") == 0) ok = whole_password(r, nonce);
        else if (is != 1 || p.n < 2 || p.data[1] != 3) ok = lyn_remote_broken(r, "sign-in");
        free(p.data);
        if (turn == 7) ok = lyn_remote_broken(r, "sign-in");
    }
    memset(word, 0, sizeof(word));
    return ok && settle(r);
}

void lyn_mysql_bye(LynRemote *r) { r->seq = 0; send_packet(r, "\1", 1); }

/* ---------------- Statements ---------------- */

typedef struct { char *name; uint8_t type; bool is_unsigned, is_bytes, is_worked_out; } Column;

/* A BLOB and a BINARY have no characters (number 63); dates, numbers and JSON say so, too */
static LynVal *letters(const Column *c, const char *s, size_t n) { return c->is_bytes ? lyn_bytes(s, n) : lyn_strn(s, n); }

/* 2 + ? is a DECIMAL with 30 places, -3.000000000000000000000000000000: those that say nothing go. A column keeps its own, 12.50 */
static LynVal *decimal(const Column *c, const char *s, size_t n) {
    if (c->is_worked_out && memchr(s, '.', n)) {
        while (s[n - 1] == '0') n--;
        if (s[n - 1] == '.') n--;
    }
    return lyn_remote_number(s, n);
}

static LynVal *whole(uint64_t v, size_t size, bool is_unsigned) {
    if (is_unsigned) {
        if (v <= INT64_MAX) return lyn_int((int64_t)v);
        char room[32];
        snprintf(room, sizeof(room), "%llu", (unsigned long long)v);
        return lyn_str(room);
    }
    return lyn_int(size == 1 ? (int8_t)v : size == 2 ? (int16_t)v : size == 4 ? (int32_t)v : (int64_t)v);
}

static LynVal *binary_value(Packet *p, const Column *c) {
    char room[64];
    size_t n = 0;
    switch (c->type) {
        case 1: return whole(bytes(p, 1), 1, c->is_unsigned);
        case 2: case 13: return whole(bytes(p, 2), 2, c->is_unsigned);
        case 3: case 9: return whole(bytes(p, 4), 4, c->is_unsigned);
        case 8: return whole(bytes(p, 8), 8, c->is_unsigned);
        case 4: { uint32_t v = (uint32_t)bytes(p, 4); float f; memcpy(&f, &v, 4); lyn_print_double(room, sizeof(room), 7, (double)f); return lyn_double(strtod(room, NULL)); }
        case 5: { uint64_t v = bytes(p, 8); double d; memcpy(&d, &v, 8); return lyn_double(d); }
        case 6: return lyn_null();
        case 7: case 10: case 12: { /* dates */
            size_t have = (size_t)bytes(p, 1);
            unsigned v[7] = {0};
            if (have >= 4) { v[0] = (unsigned)bytes(p, 2); v[1] = (unsigned)bytes(p, 1); v[2] = (unsigned)bytes(p, 1); }
            if (have >= 7) for (int i = 3; i < 6; i++) v[i] = (unsigned)bytes(p, 1);
            if (have >= 11) v[6] = (unsigned)bytes(p, 4);
            if (c->type == 10) snprintf(room, sizeof(room), "%04u-%02u-%02u", v[0], v[1], v[2]);
            else {
                int at = snprintf(room, sizeof(room), "%04u-%02u-%02u %02u:%02u:%02u", v[0], v[1], v[2], v[3], v[4], v[5]);
                if (v[6]) snprintf(room + at, sizeof(room) - (size_t)at, ".%06u", v[6]);
            }
            return lyn_str(room);
        }
        case 11: {
            size_t have = (size_t)bytes(p, 1);
            unsigned minus = 0, days = 0, h = 0, m = 0, s = 0, us = 0;
            if (have >= 8) { minus = (unsigned)bytes(p, 1); days = (unsigned)bytes(p, 4); h = (unsigned)bytes(p, 1); m = (unsigned)bytes(p, 1); s = (unsigned)bytes(p, 1); }
            if (have >= 12) us = (unsigned)bytes(p, 4);
            int at = snprintf(room, sizeof(room), "%s%02u:%02u:%02u", minus ? "-" : "", days * 24 + h, m, s);
            if (us) snprintf(room + at, sizeof(room) - (size_t)at, ".%06u", us);
            return lyn_str(room);
        }
    }
    const char *s = text(p, &n);
    return c->type == 0 || c->type == 246 ? decimal(c, s, n) : letters(c, s, n);
}

static LynVal *text_value(Packet *p, const Column *c) {
    if (p->at < p->n && p->data[p->at] == 0xfb) { p->at++; return lyn_null(); }
    size_t n = 0;
    const char *s = text(p, &n);
    char room[64];
    switch (c->type) {
        case 0: case 246: return decimal(c, s, n);
        case 1: case 2: case 3: case 8: case 9: case 13: return lyn_remote_number(s, n);
        case 4: case 5: snprintf(room, sizeof(room), "%.*s", (int)(n < 60 ? n : 60), s); return lyn_double(strtod(room, NULL));
    }
    return letters(c, s, n);
}

static bool is_eof(const Packet *p) { return p->n && p->data[0] == 0xfe && p->n < 9; }

/* The answer to a statement: an OK, or columns and rows */
static bool answer(LynRemote *r, bool prepared, bool want, LynDone *done) {
    Packet p;
    if (!read_packet(r, &p)) return false;
    uint8_t is = p.n ? p.data[0] : 0xff;
    if (is == 0xff) { bool no = say(r, &p); free(p.data); return no; }
    if (is == 0) { ok_packet(r, &p); done->changed = r->changed; free(p.data); return true; }
    if (is == 0xfb) { free(p.data); return lyn_remote_broken(r, "LOAD DATA LOCAL isn't possible here"); }
    size_t cols = (size_t)length(&p);
    free(p.data);
    if (cols > 4096) return lyn_remote_broken(r, "too many columns");
    Column *c = (Column *)calloc(cols + 1, sizeof(Column));
    bool ok = true;
    for (size_t i = 0; ok && i <= cols; i++) { /* and the EOF behind them */
        if (!(ok = read_packet(r, &p))) break;
        if (i < cols) {
            size_t n = 0;
            const char *s = "";
            bool of_table = false;
            for (int k = 0; k < 5; k++) { s = text(&p, &n); if (k == 3) of_table = n > 0; } /* catalog, schema, table, its real name, and the name */
            c[i].name = lyn_strndup(s, n);
            text(&p, &n);
            bytes(&p, 1);
            const bool plain = bytes(&p, 2) == 63;
            bytes(&p, 4);
            c[i].type = (uint8_t)bytes(&p, 1);
            c[i].is_bytes = plain && (c[i].type == 15 || (c[i].type >= 249 && c[i].type <= 254));
            c[i].is_unsigned = (bytes(&p, 2) & 0x20) != 0;
            c[i].is_worked_out = bytes(&p, 1) == 30 && !of_table;
            if (p.short_) ok = lyn_remote_broken(r, "a column");
        } else if (!is_eof(&p)) ok = lyn_remote_broken(r, "columns");
        free(p.data);
    }
    while (ok) {
        if (!(ok = read_packet(r, &p))) break;
        if (p.n && p.data[0] == 0xff) { ok = say(r, &p); free(p.data); break; }
        if (is_eof(&p)) { p.at = 3; status(r, (unsigned)bytes(&p, 2)); free(p.data); break; }
        if (want) {
            LynVal *row = lyn_obj();
            size_t nulls = 1;
            if (prepared) p.at = 1 + (cols + 9) / 8;
            for (size_t i = 0; i < cols && !p.short_; i++) {
                bool none = prepared && nulls + (i + 2) / 8 < p.n && (p.data[nulls + (i + 2) / 8] >> ((i + 2) % 8)) & 1;
                lyn_obj_set(row, c[i].name, none ? lyn_null() : prepared ? binary_value(&p, &c[i]) : text_value(&p, &c[i]));
            }
            lyn_arr_push(done->rows, row);
            if (p.short_) ok = lyn_remote_broken(r, "a row");
        }
        free(p.data);
    }
    for (size_t i = 0; i < cols; i++) free(c[i].name);
    free(c);
    return ok;
}

static bool command(LynRemote *r, char what, const char *data, size_t n) {
    LynBuf b;
    lynbuf_init_cap(&b, n + 2);
    lynbuf_putc(&b, what);
    lynbuf_append(&b, data, n);
    r->seq = 0;
    bool ok = send_packet(r, b.data, b.len);
    lynbuf_free(&b);
    return ok;
}

static void le(LynBuf *b, uint64_t v, int n) { for (int i = 0; i < n; i++) lynbuf_putc(b, (char)(v >> (8 * i))); }

/* A statement with values takes two round trips, one to prepare it and one to run it. Those that were used last stay
 * prepared, and take one. */
enum { KEPT = 64, LONGEST = 10000 };
typedef struct LynMysqlOne { char *sql; size_t len; uint32_t id; size_t takes; } One; /* the one used last stands last */

void lyn_mysql_forget(LynRemote *r) {
    for (size_t i = 0; i < r->keeps; i++) free(r->kept[i].sql);
    free(r->kept);
    r->kept = NULL;
    r->keeps = 0;
}

static One *kept(LynRemote *r, const char *sql, size_t len) {
    for (size_t i = r->keeps; i-- > 0;) {
        if (r->kept[i].len != len || memcmp(r->kept[i].sql, sql, len) != 0) continue;
        One o = r->kept[i];
        memmove(r->kept + i, r->kept + i + 1, (r->keeps - i - 1) * sizeof(One));
        r->kept[r->keeps - 1] = o;
        return &r->kept[r->keeps - 1];
    }
    return NULL;
}

/* The server forgets it; there is no answer */
static void drop(LynRemote *r, uint32_t id) {
    char b[4] = {(char)id, (char)(id >> 8), (char)(id >> 16), (char)(id >> 24)};
    if (!r->off) command(r, 0x19, b, 4);
}

static bool prepare(LynRemote *r, const char *sql, uint32_t *id, size_t *takes) {
    Packet p;
    if (!command(r, 0x16, sql, strlen(sql)) || !read_packet(r, &p)) return false;
    if (p.n && p.data[0] == 0xff) { bool no = say(r, &p); free(p.data); return no; }
    p.at = 1;
    *id = (uint32_t)bytes(&p, 4);
    size_t cols = (size_t)bytes(&p, 2);
    *takes = (size_t)bytes(&p, 2);
    bool cut = p.short_;
    free(p.data);
    if (cut) return lyn_remote_broken(r, "a prepared statement");
    for (size_t i = 0; i < (*takes ? *takes + 1 : 0) + (cols ? cols + 1 : 0); i++) { if (!read_packet(r, &p)) return false; free(p.data); }
    return true;
}

static bool execute(LynRemote *r, uint32_t id, size_t takes, const LynVal *params, bool rows, LynDone *done) {
    LynBuf b;
    lynbuf_init(&b);
    le(&b, id, 4);
    bool ok = takes == lyn_arr_len(params) || lyn_remote_fail(r, "The statement takes %zu values and got %zu", takes, lyn_arr_len(params));
    if (ok) {
        lynbuf_putc(&b, 0);
        le(&b, 1, 4);
        for (size_t i = 0; i < takes; i += 8) {
            uint8_t none = 0;
            for (size_t k = i; k < i + 8 && k < takes; k++) if (lyn_arr_get(params, k)->type == LYN_NULL) none |= (uint8_t)(1 << (k - i));
            lynbuf_putc(&b, (char)none);
        }
        lynbuf_putc(&b, 1);
        for (size_t i = 0; i < takes; i++) {
            const LynVal *v = lyn_arr_get(params, i);
            le(&b, v->type == LYN_NULL ? 6 : v->type == LYN_STR && v->own & LYN_BYTES ? 252 : 253, 2); /* numbers as text, too: MySQL finds every text that begins with no digit = 0 */
        }
        for (size_t i = 0; i < takes; i++) {
            const LynVal *v = lyn_arr_get(params, i);
            if (v->type == LYN_NULL) continue;
            size_t n = 0;
            char *s = lyn_remote_text(v, &n);
            if (n < 251) lynbuf_putc(&b, (char)n);
            else if (n < 65536) { lynbuf_putc(&b, (char)252); le(&b, n, 2); }
            else if (n < WHOLE) { lynbuf_putc(&b, (char)253); le(&b, n, 3); }
            else { lynbuf_putc(&b, (char)254); le(&b, n, 8); }
            lynbuf_append(&b, s, n);
            free(s);
        }
        ok = command(r, 0x17, b.data, b.len) && answer(r, true, rows, done);
    }
    lynbuf_free(&b);
    return ok && !r->off;
}

static bool statement(LynRemote *r, const char *sql, const LynVal *params, bool rows, LynDone *done) {
    done->changed = 0;
    if (!params) return command(r, 3, sql, strlen(sql)) && answer(r, false, rows, done);
    size_t len = strlen(sql), takes = 0;
    uint32_t id = 0;
    One *o = kept(r, sql, len);
    if (o) {
        r->code = 0;
        if (execute(r, o->id, o->takes, params, rows, done)) return true;
        if (r->off || (r->code != 1243 && r->code != 1615)) return false; /* it isn't there any more, or a table is another one now: nothing ran */
        drop(r, o->id);
        free(o->sql);
        r->keeps--;
    }
    if (!prepare(r, sql, &id, &takes)) return false;
    bool ok = execute(r, id, takes, params, rows, done);
    if (!ok || len > LONGEST) { drop(r, id); return ok; }
    if (!r->kept) r->kept = (One *)calloc(KEPT, sizeof(One));
    if (r->keeps == KEPT) {
        drop(r, r->kept[0].id);
        free(r->kept[0].sql);
        memmove(r->kept, r->kept + 1, --r->keeps * sizeof(One));
    }
    r->kept[r->keeps++] = (One){lyn_strndup(sql, len), len, id, takes};
    return true;
}

/* An error doesn't say whether its transaction is still there: a deadlock ends all of it, a name that is there twice doesn't.
 * The answer to a ping says so. Without this the app's next statements would be saved one by one */
bool lyn_mysql_run(LynRemote *r, const char *sql, const LynVal *params, bool rows, LynDone *done) {
    if (statement(r, sql, params, rows, done)) return true;
    Packet p;
    if (r->off || !r->open || !command(r, 0x0e, "", 0) || !read_packet(r, &p)) return false;
    if (p.n && p.data[0] == 0) ok_packet(r, &p);
    if (!r->open) r->lost = true;
    free(p.data);
    return false;
}

bool lyn_mysql_reset(LynRemote *r) {
    Packet p;
    LynDone d;
    lyn_mysql_forget(r); /* the server does, too */
    if (!command(r, 0x1f, "", 0) || !read_packet(r, &p)) return false;
    bool ok = p.n && p.data[0] == 0;
    free(p.data);
    return ok && lyn_mysql_run(r, "SET NAMES utf8mb4 COLLATE utf8mb4_general_ci", NULL, false, &d) && settle(r);
}
