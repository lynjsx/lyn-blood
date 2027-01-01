/* What PostgreSQL and MySQL have in common: the address, the connection, and the ? of a statement */
#define _POSIX_C_SOURCE 200809L
#include "lyn_remote.h"
#include "lyn_ascii.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { CONNECT_MS = 10000, END_MS = 3000, STATEMENT_S = 60, SCRIPT_S = 3600 };

/* ---------------- The address ---------------- */

static const struct { const char *scheme; LynDbKind kind; } SCHEMES[] = {
    {"postgres://", LYN_PGSQL}, {"postgresql://", LYN_PGSQL}, {"pgsql://", LYN_PGSQL}, {"mysql://", LYN_MYSQL}, {"mariadb://", LYN_MYSQL}, {NULL, LYN_SQLITE}};

bool lyn_remote_is_url(const char *url) {
    for (int i = 0; url && SCHEMES[i].scheme; i++) if (lyn_strncasecmp(url, SCHEMES[i].scheme, strlen(SCHEMES[i].scheme)) == 0) return true;
    return false;
}

static int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* a%40b is a@b. NULL: a % that nothing stands behind, or a 0 or a line break */
static char *decoded(const char *s, size_t n) {
    char *out = (char *)malloc(n + 1);
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '%') {
            if (i + 2 >= n) { free(out); return NULL; }
            int a = hex(s[i + 1]), b = hex(s[i + 2]);
            if (a < 0 || b < 0) { free(out); return NULL; }
            c = (char)(a * 16 + b);
            i += 2;
        }
        if ((unsigned char)c < 0x20) { free(out); return NULL; }
        out[k++] = c;
    }
    out[k] = '\0';
    return out;
}

static LynRemote *refuse(LynRemote *r, char *why, size_t cap, const char *what) {
    snprintf(why, cap, "%s", what);
    lyn_remote_free(r);
    return NULL;
}

LynRemote *lyn_remote_new(const char *url, char *why, size_t cap) {
    LynRemote *r = (LynRemote *)calloc(1, sizeof(LynRemote));
    const char *p = NULL;
    for (int i = 0; url && SCHEMES[i].scheme; i++) if (lyn_strncasecmp(url, SCHEMES[i].scheme, strlen(SCHEMES[i].scheme)) == 0) { p = url + strlen(SCHEMES[i].scheme); r->kind = SCHEMES[i].kind; }
    if (!p) return refuse(r, why, cap, "it begins with postgres:// or mysql://");
    r->tls = -1;
    r->seconds = STATEMENT_S;
    r->port = r->kind == LYN_PGSQL ? 5432 : 3306;
    const char *query = strchr(p, '?'), *end = query ? query : p + strlen(p), *slash = memchr(p, '/', (size_t)(end - p)), *at = NULL;
    const char *to = slash ? slash : end;
    for (const char *q = p; q < to; q++) if (*q == '@') at = q;
    if (at) {
        const char *colon = memchr(p, ':', (size_t)(at - p));
        r->user = decoded(p, (size_t)((colon ? colon : at) - p));
        r->password = colon ? decoded(colon + 1, (size_t)(at - colon - 1)) : lyn_strdup("");
        p = at + 1;
        if (!r->password) return refuse(r, why, cap, "a sign such as @, :, / or % in the password is written as %40, %3A, %2F or %25");
    } else r->password = lyn_strdup("");
    if (!r->user || !*r->user) return refuse(r, why, cap, "it has no user: postgres://user:password@host/name");
    if (*p == '[') { /* an IPv6 address */
        const char *close = memchr(p, ']', (size_t)(to - p));
        if (!close) return refuse(r, why, cap, "its host has a [ without a ]");
        r->host = lyn_strndup(p + 1, (size_t)(close - p - 1));
        p = close + 1;
    } else {
        const char *colon = memchr(p, ':', (size_t)(to - p));
        r->host = decoded(p, (size_t)((colon ? colon : to) - p));
        p = colon ? colon : to;
    }
    if (!r->host || !*r->host) return refuse(r, why, cap, "it has no host: postgres://user:password@host/name");
    if (p < to && *p == ':') {
        char *left = NULL;
        long port = strtol(p + 1, &left, 10);
        if (left != to || port < 1 || port > 65535) return refuse(r, why, cap, "its port isn't a number from 1 to 65535; a / or @ in the password is written as %2F or %40");
        r->port = (int)port;
    } else if (p != to) return refuse(r, why, cap, "its host can't be read");
    r->name = slash ? decoded(slash + 1, (size_t)(end - slash - 1)) : NULL;
    if (!r->name || !*r->name || strchr(r->name, '/')) return refuse(r, why, cap, "it doesn't name the database: postgres://user:password@host/name");
    for (const char *q = query; q && *q; q = strchr(q, '&')) {
        q++;
        const char *eq = strchr(q, '='), *e = strchr(q, '&');
        if (!e) e = q + strlen(q);
        if (!eq || eq > e) continue;
        char *key = decoded(q, (size_t)(eq - q)), *val = decoded(eq + 1, (size_t)(e - eq - 1));
        const char *k = key ? key : "", *v = val ? val : "";
        const char *bad = NULL;
        if (lyn_strcasecmp(k, "sslmode") == 0 || lyn_strcasecmp(k, "ssl-mode") == 0) {
            if (lyn_strcasecmp(v, "disable") == 0 || lyn_strcasecmp(v, "disabled") == 0) r->tls = 0;
            else if (lyn_strcasecmp(v, "no-verify") == 0) r->tls = 2;
            else if (lyn_strncasecmp(v, "require", 7) == 0 || lyn_strncasecmp(v, "verify", 6) == 0) r->tls = 1;
            else bad = "sslmode takes require, no-verify or disable";
        } else if (lyn_strcasecmp(k, "sslrootcert") == 0 || lyn_strcasecmp(k, "ssl-ca") == 0) { free(r->ca); r->ca = lyn_strdup(v); }
        else if (lyn_strcasecmp(k, "timeout") == 0) {
            r->seconds = atoi(v);
            if (r->seconds < 1 || r->seconds > SCRIPT_S) bad = "timeout takes seconds, 1 to 3600";
        } /* others belong to other programs that read the same address */
        free(key);
        free(val);
        if (bad) return refuse(r, why, cap, bad);
    }
    return r;
}

char *lyn_remote_shown(const LynRemote *r) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%s://%s:%d/%s", r->kind == LYN_PGSQL ? "postgres" : "mysql", r->host, r->port, r->name);
    return lynbuf_steal(&b);
}

/* ---------------- The connection ---------------- */

bool lyn_remote_fail(LynRemote *r, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->why, sizeof(r->why), fmt, ap);
    va_end(ap);
    return false;
}

static void hang_up(LynRemote *r) {
    if (r->c) lyn_conn_close(r->c);
    r->c = NULL;
    if (r->open) r->lost = true;
    r->open = r->failed = r->off = false;
    lyn_mysql_forget(r);
}

bool lyn_remote_broken(LynRemote *r, const char *what) {
    const char *net = r->c ? lyn_conn_error(r->c) : "";
    if (what) lyn_remote_fail(r, "The database server's answer can't be read: %s", what);
    else lyn_remote_fail(r, "The connection to the database ended: %s", *net ? net : "the server closed it");
    r->off = true;
    return false;
}

void lyn_remote_setup(LynRemote *r, bool begins) {
    r->setting_up = begins;
    while (begins && r->setups) free(r->setup[--r->setups]);
}

void lyn_remote_free(LynRemote *r) {
    if (!r) return;
    if (r->c) { lyn_conn_limit(r->c, 1000); if (r->kind == LYN_PGSQL) lyn_pg_bye(r); else lyn_mysql_bye(r); }
    hang_up(r);
    if (r->password) memset(r->password, 0, strlen(r->password));
    free(r->host); free(r->user); free(r->password); free(r->name); free(r->ca);
    lyn_remote_setup(r, true);
    free(r->setup);
    free(r);
}

/* What @Init has set for the connection, on a new or a clean one */
static bool set_up(LynRemote *r) {
    for (size_t i = 0; i < r->setups; i++) {
        LynDone d = {0};
        if (!(r->kind == LYN_PGSQL ? lyn_pg_run(r, r->setup[i], NULL, false, &d) : lyn_mysql_run(r, r->setup[i], NULL, false, &d))) return false;
    }
    return true;
}

static bool connected(LynRemote *r, int ms) {
    if (r->lost) return lyn_remote_fail(r, "The database or its connection ended this transaction, so nothing of it was kept");
    if (r->c && !r->open && lyn_conn_wait(r->c, 0) != 0) hang_up(r); /* nobody asked anything: the server says goodbye, or has hung up */
    if (r->c) return true;
    int64_t now = (int64_t)time(NULL);
    if (now < r->again) return lyn_remote_fail(r, "The database server %s:%d couldn't be reached a moment ago", r->host, r->port);
    char why[400] = "";
    r->c = lyn_conn_open(r->host, r->port, ms, false, why, sizeof(why));
    if (!r->c) {
        r->again = now + 2; /* a request that needs ten statements doesn't wait ten times */
        return lyn_remote_fail(r, "The database server %s:%d can't be reached: %s", r->host, r->port, why);
    }
    int asked = r->tls;
    if (r->tls < 0) r->tls = lyn_conn_is_near(r->c) ? 0 : 1; /* a password doesn't cross the internet for all to see */
    bool ok = r->kind == LYN_PGSQL ? lyn_pg_sign_in(r) : lyn_mysql_sign_in(r);
    r->tls = asked;
    if (ok) ok = set_up(r);
    if (!ok) { snprintf(why, sizeof(why), "%.390s", r->why); hang_up(r); r->again = now + 2; return lyn_remote_fail(r, "%s", why); }
    r->again = 0;
    return true;
}

/* ---------------- Reading SQL ---------------- */

static bool word_is(const char *sql, const char *word) {
    size_t n = strlen(word);
    return lyn_strncasecmp(sql, word, n) == 0 && !isalnum((unsigned char)sql[n]) && sql[n] != '_';
}

/* Behind a text, a quoted name or a comment that begins at p; p itself when none does */
static const char *past(LynDbKind kind, const char *sql, const char *p) {
    char c = *p;
    if (c == '\'' || c == '"' || (c == '`' && kind == LYN_MYSQL)) {
        bool back = kind == LYN_MYSQL ? c != '`' : c == '\'' && p > sql && (p[-1] == 'E' || p[-1] == 'e') && (p - 1 == sql || !(isalnum((unsigned char)p[-2]) || p[-2] == '_'));
        for (p++; *p; p++) {
            if (back && *p == '\\' && p[1]) { p++; continue; }
            if (*p != c) continue;
            if (p[1] == c) { p++; continue; }
            return p + 1;
        }
        return p;
    }
    if (c == '-' && p[1] == '-' && (kind != LYN_MYSQL || !p[2] || isspace((unsigned char)p[2]))) { while (*p && *p != '\n') p++; return p; }
    if (c == '#' && kind == LYN_MYSQL) { while (*p && *p != '\n') p++; return p; }
    if (c == '/' && p[1] == '*') {
        int deep = 1;
        for (p += 2; *p && deep; p++) {
            if (*p == '*' && p[1] == '/') { deep--; p++; }
            else if (*p == '/' && p[1] == '*' && kind == LYN_PGSQL) { deep++; p++; }
        }
        return p;
    }
    if (c == '$' && kind == LYN_PGSQL && (p == sql || !(isalnum((unsigned char)p[-1]) || p[-1] == '_'))) {
        const char *q = p + 1;
        if (isdigit((unsigned char)*q)) return p;
        while (isalnum((unsigned char)*q) || *q == '_' || (unsigned char)*q >= 0x80) q++;
        if (*q != '$') return p;
        size_t n = (size_t)(q + 1 - p);
        for (q++; *q; q++) if (*q == '$' && strncmp(q, p, n) == 0) return q + n;
        return q;
    }
    return p;
}

/* Behind the ; of the statement that begins at sql, or its end */
static const char *statement_end(LynDbKind kind, const char *sql) {
    bool body = false; /* CREATE TRIGGER … BEGIN …; …; END has ; of its own: such a one is the last of its file */
    int word = 0;
    bool create = false, program = false;
    for (const char *p = sql; *p;) {
        const char *q = past(kind, sql, p);
        if (q != p) { p = q; continue; }
        if (isalpha((unsigned char)*p)) {
            const char *w = p;
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            size_t n = (size_t)(p - w);
            word++;
#define IS(t) (n == sizeof(t) - 1 && lyn_strncasecmp(w, t, n) == 0)
            if (word == 1) create = IS("CREATE");
            program = program || (create && word < 8 && (IS("TRIGGER") || IS("PROCEDURE") || IS("FUNCTION") || IS("EVENT")));
            body = body || (kind == LYN_MYSQL && program && IS("BEGIN"));
#undef IS
            continue;
        }
        if (*p == ';' && !body) return p + 1;
        p++;
    }
    return sql + strlen(sql);
}

static const char *next_statement(LynDbKind kind, const char *p) {
    for (;;) {
        while (*p == ';' || isspace((unsigned char)*p)) p++;
        if (*p != '-' && *p != '/' && *p != '#') return p;
        const char *q = past(kind, p, p);
        if (q == p) return p;
        p = q;
    }
}

bool lyn_sql_is_more(LynDbKind kind, const char *sql) { return *next_statement(kind, statement_end(kind, sql)) != '\0'; }

int lyn_sql_stays(LynDbKind kind, const char *sql) {
    enum { NAMES = 7 };
    static const char *const FIRST[][NAMES + 1] = { /* a statement that begins with it */
        [LYN_SQLITE] = {"PRAGMA", "ATTACH", "DETACH", NULL},
        [LYN_PGSQL] = {"SET", "PREPARE", "LISTEN", "LOAD", "DO", "CALL", "RESET", NULL},
        [LYN_MYSQL] = {"SET", "PREPARE", "HANDLER", "LOCK", "DO", "CALL", NULL}};
    static const char *const ANY[] = {"HOLD", "set_config", "pg_advisory_lock", "pg_advisory_lock_shared", "pg_try_advisory_lock", "pg_try_advisory_lock_shared", "GET_LOCK", NULL};
    bool start = true, makes = false;
    char last[32] = "";
    int stays = 0;
    for (const char *p = sql; *p;) {
        const char *q = past(kind, sql, p);
        if (q != p) {
            if (kind == LYN_MYSQL && *p == '/' && (p[2] == '!' || (p[2] == 'M' && p[3] == '!'))) stays = 1; /* no comment for MySQL */
            p = q;
            continue;
        }
        if (*p == ';') { start = true; makes = false; p++; continue; }
        if (*p == '@' && kind == LYN_MYSQL) { if (p[1] == '@') p++; else stays = 1; p++; continue; }
        if (!isalpha((unsigned char)*p) && *p != '_') { p++; continue; }
        char word[32];
        size_t n = 0;
        for (; isalnum((unsigned char)*p) || *p == '_'; p++) if (n + 1 < sizeof(word)) word[n++] = *p;
        word[n] = '\0';
        if (start) {
            makes = lyn_strcasecmp(word, "CREATE") == 0 || lyn_strcasecmp(word, "ALTER") == 0;
            const char *next = p + strspn(p, " \t\r\n");
            bool ends = kind == LYN_PGSQL && lyn_strcasecmp(word, "SET") == 0 && (word_is(next, "LOCAL") || word_is(next, "TRANSACTION") || word_is(next, "CONSTRAINTS")); /* with its transaction */
            for (int i = 0; FIRST[kind][i] && !ends; i++) if (lyn_strcasecmp(word, FIRST[kind][i]) == 0) stays = 1;
            if (kind == LYN_MYSQL && lyn_strcasecmp(word, "USE") == 0) return 2;
        }
        if ((lyn_strcasecmp(word, "TEMP") == 0 || lyn_strcasecmp(word, "TEMPORARY") == 0) && (makes || lyn_strcasecmp(last, "INTO") == 0)) stays = 1;
        for (int i = 0; ANY[i] && kind != LYN_SQLITE; i++) if (lyn_strcasecmp(word, ANY[i]) == 0) stays = 1;
        memcpy(last, word, sizeof(last));
        start = false;
    }
    return stays;
}

static bool one_of(const char *sql, const char *const *words) {
    for (int i = 0; words[i]; i++) if (word_is(sql, words[i])) return true;
    return false;
}

static const char *const READS[] = {"SELECT", "WITH", "VALUES", "TABLE", NULL};

static const char *first_word_of(LynDbKind kind, const char *sql) {
    const char *p = next_statement(kind, sql);
    while (*p == '(') p = next_statement(kind, p + 1);
    return p;
}

int lyn_sql_writes(LynDbKind kind, const char *sql) {
    static const char *const ROWS[] = {"INSERT", "REPLACE", "UPDATE", "DELETE", NULL}, *const INSIDE[] = {"INSERT", "UPDATE", "DELETE", "MERGE", NULL},
        *const NOTHING[] = {"EXPLAIN", "BEGIN", "START", "COMMIT", "END", "ROLLBACK", "SAVEPOINT", "RELEASE", "SHOW", "DESCRIBE", "DESC", "PRAGMA", "SET", "RESET", "ANALYZE", "LISTEN", "UNLISTEN", "NOTIFY",
                            "LOCK", "UNLOCK", "KILL", "CHECKPOINT", "DISCARD", "DECLARE", "FETCH", "CLOSE", NULL};
    const char *first = first_word_of(kind, sql);
    if (lyn_sql_is_more(kind, sql)) return 2;
    if (one_of(first, ROWS)) return 1;
    if (!one_of(first, READS)) return !*first || (one_of(first, NOTHING) && !word_is(first, "EXPLAIN")) ? 0 : 2;
    int writes = 0;
    for (const char *p = sql; *p;) {
        const char *q = past(kind, sql, p);
        if (q != p) { if (*p == '/' && kind == LYN_MYSQL && (p[2] == '!' || p[2] == 'M')) return 2; p = q; continue; }
        if (!isalpha((unsigned char)*p) && *p != '_') { p++; continue; }
        if (word_is(p, "INTO")) return 2;
        if (one_of(p, INSIDE)) writes = 1;
        while (isalnum((unsigned char)*p) || *p == '_') p++;
    }
    return writes;
}

bool lyn_sql_is_read(LynDbKind kind, const char *sql) { return one_of(first_word_of(kind, sql), READS) && lyn_sql_writes(kind, sql) == 0; }
bool lyn_sql_is_rollback(LynDbKind kind, const char *sql) { return word_is(next_statement(kind, sql), "ROLLBACK"); }
bool lyn_sql_is_commit(LynDbKind kind, const char *sql) {
    static const char *const WORDS[] = {"COMMIT", "END", "BEGIN", "START", NULL};
    return one_of(next_statement(kind, sql), WORDS);
}

char *lyn_sql_low(const char *s) {
    char *low = lyn_strdup(s);
    for (char *p = low; *p; p++) *p = (char)tolower((unsigned char)*p);
    return low;
}

LynVal *lyn_sql_names(LynDbKind kind, const char *sql, const char **target) {
    static const char *const BEFORE[] = {"insert", "or", "ignore", "replace", "abort", "fail", "rollback", "into", "update", "delete", "from", "only", "low_priority", "high_priority", "delayed", "quick", NULL},
        *const NEVER[] = {"select", "from", "where", "order", "by", "and", "or", "in", "as", "on", "join", "not", "null", "into", "insert", "update", "delete", "set", NULL}; /* no table has such a name without quotes */
    LynVal *all = lyn_obj();
    LynBuf name;
    lynbuf_init(&name);
    if (target) *target = "";
    /* A statement that writes names its tables before its columns: "UPDATE a SET id = 1" changes a, and nothing that has an id */
    const char *first = first_word_of(kind, sql);
    const bool rows = word_is(first, "INSERT") || word_is(first, "REPLACE"), sets = word_is(first, "UPDATE"), ends = target && (rows || sets || word_is(first, "DELETE"));
    for (const char *p = sql; *p;) {
        const char *q = past(kind, sql, p), *from = p, *to = q;
        if (ends && q == p && (rows ? *p == '(' || word_is(p, "VALUES") || word_is(p, "VALUE") || word_is(p, "SELECT") || word_is(p, "DEFAULT") || word_is(p, "SET") || word_is(p, "WITH") : sets ? word_is(p, "SET") : word_is(p, "WHERE") || word_is(p, "RETURNING"))) break;
        char end = *p == '"' || *p == '`' ? *p : *p == '[' && kind == LYN_SQLITE ? ']' : '\0';
        if (end) {
            if (q == p) { for (q = p + 1; *q && *q != end; q++) {} if (*q) q++; } /* past() knows only those of a server */
            from = p + 1;
            to = q > from && q[-1] == end ? q - 1 : q;
        } else if (q != p) { p = q; continue; }
        else if (isalpha((unsigned char)*p) || *p == '_' || (unsigned char)*p >= 0x80) {
            while (isalnum((unsigned char)*q) || *q == '_' || *q == '$' || (unsigned char)*q >= 0x80) q++;
            to = q;
        } else { p++; continue; }
        lynbuf_clear(&name);
        for (; from < to; from++) { lynbuf_putc(&name, (char)tolower((unsigned char)*from)); if (end && *from == end && from + 1 < to) from++; }
        bool never = false;
        for (int i = 0; !end && !never && NEVER[i]; i++) never = strcmp(NEVER[i], name.data) == 0;
        if (never) { p = q; continue; }
        if (name.len) lyn_obj_set_bool(all, name.data, true);
        bool before = !end;
        for (int i = 0; before && BEFORE[i]; i++) if (strcmp(BEFORE[i], name.data) == 0) before = false;
        if (target && !**target && name.len && (end || before)) *target = all->u.o.entries[all->u.o.len - 1].key;
        if (all->u.o.len > 300) { lyn_free(all); lynbuf_free(&name); return NULL; }
        p = q;
    }
    lynbuf_free(&name);
    return all;
}

/* The ? and :names of a statement become $1, $2 (PostgreSQL) or ?, and list gets their values in that order. ?? is a ? of the
 * statement's own, as PostgreSQL has it for json. */
static char *numbered(LynDbKind kind, const char *sql, const LynVal *params, LynVal *list) {
    LynBuf b;
    lynbuf_init(&b);
    size_t n = 0;
    bool named = params->type == LYN_OBJ;
    for (const char *p = sql; *p;) {
        const char *q = past(kind, sql, p);
        if (q != p) { lynbuf_append(&b, p, (size_t)(q - p)); p = q; continue; }
        const LynVal *v = NULL;
        if (!named && *p == '?') {
            if (p[1] == '?') { lynbuf_putc(&b, '?'); p += 2; continue; }
            v = n < params->u.a.len ? params->u.a.items[n] : NULL;
            p++;
        } else if (named && *p == ':' && p[1] == ':') { lynbuf_puts(&b, "::"); p += 2; continue; }
        else if (named && *p == ':' && (isalpha((unsigned char)p[1]) || p[1] == '_')) {
            const char *e = p + 1;
            while (isalnum((unsigned char)*e) || *e == '_') e++;
            for (size_t i = 0; i < params->u.o.len; i++) {
                const char *k = params->u.o.entries[i].key;
                if (*k == ':' || *k == '@' || *k == '$') k++;
                if (strlen(k) == (size_t)(e - p - 1) && strncmp(k, p + 1, (size_t)(e - p - 1)) == 0) v = params->u.o.entries[i].val;
            }
            p = e;
        } else { lynbuf_putc(&b, *p++); continue; }
        lyn_arr_push(list, v ? lyn_clone(v) : lyn_null());
        n++;
        if (kind == LYN_PGSQL) lynbuf_appendf(&b, "$%zu", n); else lynbuf_putc(&b, '?');
    }
    return lynbuf_steal(&b);
}

/* What counts up by itself is written in another way on each server. A migration says it as SQLite does, which neither of them would take */
char *lyn_remote_ids(LynDbKind kind, const char *sql) {
    static const char *const WORDS[] = {"INTEGER", "PRIMARY", "KEY", "AUTOINCREMENT"};
    if (kind == LYN_SQLITE) return lyn_strdup(sql);
    LynBuf b;
    lynbuf_init(&b);
    for (const char *p = sql; *p;) {
        const char *q = past(kind, sql, p);
        if (q != p) { lynbuf_append(&b, p, (size_t)(q - p)); p = q; continue; }
        if (p == sql || !(isalnum((unsigned char)p[-1]) || p[-1] == '_')) {
            int w = 0;
            for (q = p; w < 4; w++) {
                const size_t n = strlen(WORDS[w]);
                if (lyn_strncasecmp(q, WORDS[w], n) != 0 || isalnum((unsigned char)q[n]) || q[n] == '_') break;
                q += n;
                if (w < 3) while (isspace((unsigned char)*q)) q++;
            }
            if (w == 4) { lynbuf_puts(&b, kind == LYN_PGSQL ? "BIGSERIAL PRIMARY KEY" : "BIGINT NOT NULL AUTO_INCREMENT PRIMARY KEY"); p = q; continue; }
        }
        lynbuf_putc(&b, *p++);
    }
    return lynbuf_steal(&b);
}

char *lyn_remote_text(const LynVal *v, size_t *n) {
    char room[64];
    if (v->type == LYN_STR) { char *s = (char *)malloc(v->u.s.len + 1); memcpy(s, v->u.s.ptr, v->u.s.len); s[v->u.s.len] = '\0'; *n = v->u.s.len; return s; }
    if (v->type == LYN_BOOL) snprintf(room, sizeof(room), "%d", v->u.b ? 1 : 0);
    else if (v->type == LYN_INT) snprintf(room, sizeof(room), "%lld", (long long)v->u.i);
    else if (v->type == LYN_DOUBLE) lyn_print_double(room, sizeof(room), 17, v->u.d);
    else { char *js = lyn_json_stringify(v); *n = strlen(js); return js; }
    *n = strlen(room);
    return lyn_strdup(room);
}

/* SUM and COUNT come as numbers of any length: a whole one that fits is an integer. 12.50 stays text, so that no cent is lost. */
LynVal *lyn_remote_number(const char *s, size_t n) {
    size_t i = n && *s == '-' ? 1 : 0, from = i;
    while (i < n && isdigit((unsigned char)s[i])) i++;
    if (i != n || i == from || i - from > 18) return lyn_strn(s, n);
    char room[24];
    snprintf(room, sizeof(room), "%.*s", (int)n, s);
    return lyn_int(strtoll(room, NULL, 10));
}

/* ---------------- Running ---------------- */

/* The server would go on with a statement that nobody waits for any more, and keep its locks, for as long as it takes: another
 * connection asks it to end this one */
static void end_there(const LynRemote *r) {
    LynRemote other = {0};
    other.kind = r->kind;
    other.host = r->host; other.user = r->user; other.password = r->password; other.name = r->name; other.ca = r->ca;
    other.port = r->port;
    other.tls = r->tls;
    if (connected(&other, END_MS)) {
        char sql[64];
        LynDone d = {0};
        snprintf(sql, sizeof(sql), r->kind == LYN_PGSQL ? "SELECT pg_terminate_backend(%u)" : "KILL %u", (unsigned)r->number);
        if (r->kind == LYN_PGSQL) lyn_pg_run(&other, sql, NULL, false, &d); else lyn_mysql_run(&other, sql, NULL, false, &d);
        if (other.c && !other.off) { if (r->kind == LYN_PGSQL) lyn_pg_bye(&other); else lyn_mysql_bye(&other); }
    }
    hang_up(&other);
}

/* The statement may leave something behind, also when it failed half-way. What @Init sets belongs to every connection. */
static void note(LynRemote *r, const char *sql) {
    int stays = lyn_sql_stays(r->kind, sql);
    if (stays > r->stays) r->stays = stays;
    if (!r->setting_up || r->setups == 64 || !word_is(next_statement(r->kind, sql), "SET") || lyn_sql_is_more(r->kind, sql)) return;
    r->setup = (char **)realloc(r->setup, (r->setups + 1) * sizeof(char *));
    r->setup[r->setups++] = lyn_strdup(sql);
}

/* After each statement: an answer that broke off ends the connection */
static bool after(LynRemote *r, bool ok) {
    if (r->off && r->c && lyn_conn_is_late(r->c)) end_there(r);
    if (r->off) hang_up(r);
    return ok;
}

bool lyn_remote_run(LynRemote *r, const char *sql, const LynVal *params, bool rows, LynDone *done) {
    done->rows = rows ? lyn_arr() : NULL;
    done->changed = 0;
    r->why[0] = '\0';
    const char *first = next_statement(r->kind, sql);
    if (r->lost && word_is(first, "ROLLBACK")) { /* one within another is over; the outer one stays lost, so that nothing more is written in it */
        const char *to = next_statement(r->kind, first + 8);
        if (word_is(to, "TO")) return connected(r, CONNECT_MS);
        r->lost = false;
        return true;
    }
    if (r->lost && word_is(first, "COMMIT")) { connected(r, CONNECT_MS); r->lost = false; return false; }
    if (!connected(r, CONNECT_MS)) return false;
    lyn_conn_limit(r->c, r->seconds * 1000);
    note(r, sql);
    if (!params || (params->type != LYN_ARR && params->type != LYN_OBJ)) return after(r, r->kind == LYN_PGSQL ? lyn_pg_run(r, sql, NULL, rows, done) : lyn_mysql_run(r, sql, NULL, rows, done));
    LynVal *list = lyn_arr();
    char *text = numbered(r->kind, sql, params, list);
    bool ok = r->kind == LYN_PGSQL ? lyn_pg_run(r, text, list, rows, done) : lyn_mysql_run(r, text, lyn_arr_len(list) ? list : NULL, rows, done);
    free(text);
    lyn_free(list);
    return after(r, ok);
}

bool lyn_remote_script(LynRemote *r, const char *sql, int64_t *changed) {
    int64_t none;
    if (!changed) changed = &none;
    *changed = 0;
    r->why[0] = '\0';
    if (!connected(r, CONNECT_MS)) return false;
    lyn_conn_limit(r->c, SCRIPT_S * 1000);
    note(r, sql);
    if (r->kind == LYN_PGSQL) return after(r, lyn_pg_script(r, sql, changed));
    for (const char *p = next_statement(r->kind, sql); *p;) {
        const char *e = statement_end(r->kind, p);
        char *one = lyn_strndup(p, (size_t)(e - p));
        for (size_t n = strlen(one); n && (one[n - 1] == ';' || isspace((unsigned char)one[n - 1])); n--) one[n - 1] = '\0';
        LynDone d;
        d.rows = NULL;
        d.changed = 0;
        bool ok = lyn_mysql_run(r, one, NULL, false, &d);
        free(one);
        if (!after(r, ok)) return false;
        *changed += d.changed;
        p = next_statement(r->kind, e);
    }
    return true;
}

bool lyn_remote_in_transaction(const LynRemote *r) { return r->open || r->lost; }

bool lyn_remote_end(LynRemote *r) {
    if (r->lost) { r->lost = false; return true; }
    if (!r->open) return false;
    LynDone d;
    if (!lyn_remote_run(r, "ROLLBACK", NULL, false, &d)) hang_up(r); /* then the server rolls it back */
    r->open = r->failed = r->lost = false;
    return true;
}

void lyn_remote_clean(LynRemote *r) {
    int stays = r->stays;
    r->stays = 0;
    r->id = r->changed = 0;
    if (!stays || !r->c || r->open) return;
    LynDone d = {0};
    lyn_conn_limit(r->c, END_MS);
    bool ok = stays == 1 && (r->kind == LYN_PGSQL ? lyn_pg_run(r, "DISCARD ALL", NULL, false, &d) : lyn_mysql_reset(r)) && set_up(r);
    if (ok && !r->off) return;
    if (!r->off) { if (r->kind == LYN_PGSQL) lyn_pg_bye(r); else lyn_mysql_bye(r); } /* the next statement makes a new one */
    hang_up(r);
}

/* ---------------- Lyn's own tables ---------------- */

static bool swap(char **sql, const char *from, const char *to) {
    char *at = strstr(*sql, from);
    if (!at) return false;
    LynBuf b;
    lynbuf_init(&b);
    const char *p = *sql;
    for (; at; at = strstr(p, from)) { lynbuf_append(&b, p, (size_t)(at - p)); lynbuf_puts(&b, to); p = at + strlen(from); }
    lynbuf_puts(&b, p);
    free(*sql);
    *sql = lynbuf_steal(&b);
    return true;
}

char *lyn_own_sql(const LynDb *db, const char *sql) {
    LynDbKind kind = lyn_db_kind(db);
    char *s = lyn_strdup(sql);
    if (kind == LYN_SQLITE) return s;
    bool pg = kind == LYN_PGSQL;
    if (strncmp(s, "CREATE TABLE", 12) == 0 || strncmp(s, "ALTER TABLE", 11) == 0) {
        swap(&s, "INTEGER PRIMARY KEY AUTOINCREMENT", pg ? "BIGSERIAL PRIMARY KEY" : "BIGINT NOT NULL AUTO_INCREMENT PRIMARY KEY");
        swap(&s, "lyn_roles (name", pg ? "lyn_roles (id BIGSERIAL UNIQUE, name" : "lyn_roles (id BIGINT NOT NULL AUTO_INCREMENT UNIQUE, name"); /* SQLite numbers its rows itself */
        swap(&s, " INTEGER", " BIGINT");
        swap(&s, "TEXT PRIMARY KEY", "VARCHAR(190) NOT NULL PRIMARY KEY");
        if (!pg) { /* MySQL gives text a default only as an expression, and TEXT there has 64 KB */
            static const char *const KEYS[] = {"role_name", "permission_name", "user_id", "slug", "status", "effect", "unique_key", NULL}; /* in a key it wants a length */
            for (int i = 0; KEYS[i]; i++) {
                char from[60], to[60];
                snprintf(from, sizeof(from), " %s TEXT", KEYS[i]);
                snprintf(to, sizeof(to), " %s VARCHAR(190)", KEYS[i]);
                swap(&s, from, to);
                from[0] = to[0] = '(';
                swap(&s, from, to);
                from[0] = to[0] = ',';
                swap(&s, from, to);
            }
            swap(&s, "data TEXT", "data LONGTEXT");
            swap(&s, "TEXT NOT NULL DEFAULT ''", "LONGTEXT NOT NULL DEFAULT ('')");
            swap(&s, "TEXT DEFAULT ''", "LONGTEXT DEFAULT ('')");
            swap(&s, "payload TEXT", "payload LONGTEXT");
            swap(&s, "TEXT DEFAULT 'general'", "VARCHAR(190) DEFAULT 'general'");
            swap(&s, "TEXT DEFAULT (datetime('now'))", "VARCHAR(40) DEFAULT (DATE_FORMAT(UTC_TIMESTAMP(), '%Y-%m-%d %H:%i:%s'))");
            if (strncmp(s, "CREATE", 6) == 0) { LynBuf b; lynbuf_init(&b); lynbuf_appendf(&b, "%s DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_bin", s); free(s); s = lynbuf_steal(&b); }
        } else swap(&s, "datetime('now')", "to_char(now() AT TIME ZONE 'utc', 'YYYY-MM-DD HH24:MI:SS')");
        return s;
    }
    swap(&s, "rowid", "id");
    if (pg) {
        if (swap(&s, "INSERT OR IGNORE INTO", "INSERT INTO")) { LynBuf b; lynbuf_init(&b); lynbuf_appendf(&b, "%s ON CONFLICT DO NOTHING", s); free(s); s = lynbuf_steal(&b); }
        return s;
    }
    if (strncmp(s, "CREATE INDEX IF NOT EXISTS", 26) == 0) swap(&s, "INDEX IF NOT EXISTS", "INDEX"); /* (whoever calls has looked) */
    if (swap(&s, " ON CONFLICT DO NOTHING", "")) swap(&s, "INSERT INTO", "INSERT IGNORE INTO");
    swap(&s, "INSERT OR IGNORE INTO", "INSERT IGNORE INTO");
    char *on = strstr(s, "ON CONFLICT("), *set = on ? strstr(on, "DO UPDATE SET ") : NULL;
    if (set) { /* ON CONFLICT(name) DO UPDATE SET a = excluded.a */
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_append(&b, s, (size_t)(on - s));
        lynbuf_puts(&b, "ON DUPLICATE KEY UPDATE ");
        for (const char *p = set + 14; *p;) {
            if (strncmp(p, "excluded.", 9) != 0) { lynbuf_putc(&b, *p++); continue; }
            p += 9;
            size_t n = 0;
            while (isalnum((unsigned char)p[n]) || p[n] == '_') n++;
            lynbuf_appendf(&b, "VALUES(%.*s)", (int)n, p);
            p += n;
        }
        free(s);
        s = lynbuf_steal(&b);
    }
    return s;
}

bool lyn_own_script(LynDb *db, const char *sql) {
    if (lyn_db_kind(db) == LYN_SQLITE) return lyn_db_exec_script(db, sql);
    bool ok = true;
    for (const char *p = next_statement(LYN_PGSQL, sql); *p && ok;) {
        const char *e = statement_end(LYN_PGSQL, p);
        char *one = lyn_strndup(p, (size_t)(e - p)), name[100] = "", table[100] = "";
        if (e > p && e[-1] == ';') one[e - p - 1] = '\0';
        /* Looked for first: with IF NOT EXISTS PostgreSQL still wants the right to make it, and MySQL has none for an index */
        bool there = (sscanf(one, "CREATE TABLE IF NOT EXISTS %99[a-z_]", name) == 1 && lyn_db_has_table(db, name))
            || ((sscanf(one, "CREATE INDEX IF NOT EXISTS %99[a-z_] ON %99[a-z_]", name, table) == 2 || sscanf(one, "CREATE UNIQUE INDEX IF NOT EXISTS %99[a-z_] ON %99[a-z_]", name, table) == 2) && lyn_db_has_index(db, table, name));
        if (!there) {
            char *own = lyn_own_sql(db, one);
            bool quiet = db->quiet;
            db->quiet = true;
            ok = lyn_db_exec_script(db, own);
            db->quiet = quiet;
            /* two processes that start at once: the other one made it in between (and the question for it has an error of its own) */
            char why[sizeof(db->last_err)];
            snprintf(why, sizeof(why), "%s", db->last_err);
            if (!ok && *name) ok = *table ? lyn_db_has_index(db, table, name) : lyn_db_has_table(db, name);
            if (!ok && !quiet) fprintf(stderr, "[lyn] SQL: %s in: %.200s\n", why, own);
            free(own);
        }
        free(one);
        p = next_statement(LYN_PGSQL, e);
    }
    return ok;
}

int64_t lyn_own_exec(LynDb *db, const char *sql, const LynVal *params) {
    char *own = lyn_own_sql(db, sql);
    int64_t n = lyn_db_exec(db, own, params);
    free(own);
    return n;
}

bool lyn_own_lock(LynDb *db, const char *table) {
    char sql[200];
    if (lyn_db_kind(db) == LYN_SQLITE) return true;
    if (lyn_db_kind(db) == LYN_PGSQL) snprintf(sql, sizeof(sql), "LOCK TABLE %s IN SHARE ROW EXCLUSIVE MODE", table);
    else snprintf(sql, sizeof(sql), "SELECT COUNT(*) AS n FROM %s FOR UPDATE", table);
    LynVal *r = lyn_db_try(db, sql, NULL);
    bool ok = r != NULL;
    lyn_free(r);
    return ok;
}
