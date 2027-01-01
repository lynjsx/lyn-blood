/* The services of an app in its tests (tests.blood): SQLite in memory, and small things that are remembered until the test ends.
 * The numbers are those of sdk/lyn/services.blood. Every test runs on a thread of its own, with everything of its own. */
#include <dirent.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "kinds.h"

typedef struct { char *p; size_t n, cap; } Text;
typedef struct { char *key, *value; } Pair;
static _Thread_local sqlite3 *db;
static _Thread_local Text answer, mails;
static _Thread_local Pair kept[512];
static _Thread_local int kept_n;
static _Thread_local long long account;
static _Thread_local struct { char *name; uint8_t *data; size_t n; } sent[64]; /* files, as lyn.a_file(..) makes them */
static _Thread_local int sent_n;

static void add(Text *t, const char *s, size_t n) {
    if (t->n + n + 1 > t->cap) { t->cap = (t->n + n + 1) * 2; t->p = realloc(t->p, t->cap); if (!t->p) abort(); }
    memcpy(t->p + t->n, s, n);
    t->n += n;
    t->p[t->n] = 0;
}
static void adds(Text *t, const char *s) { add(t, s, strlen(s)); }
static void add_json(Text *t, const char *s, size_t n) {
    adds(t, "\"");
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char b[8];
        if (c == '"' || c == '\\') { b[0] = '\\'; b[1] = (char)c; add(t, b, 2); }
        else if (c < 32) { snprintf(b, sizeof(b), "\\u%04x", c); adds(t, b); }
        else add(t, s + i, 1);
    }
    adds(t, "\"");
}
/* The JSON text at p, without its quotes; p goes behind it */
static char *a_text_of(const char **p, size_t *n) {
    Text t = {0};
    adds(&t, "");
    *n = 0;
    if (**p != '"') return t.p;
    for ((*p)++; **p && **p != '"'; (*p)++) {
        if (**p != '\\') { add(&t, *p, 1); continue; }
        (*p)++;
        char c = **p;
        if (c == 'u') { unsigned v = 0; sscanf(*p + 1, "%4x", &v); *p += 4; c = (char)v; } /* (only the control characters come so) */
        else if (c == 'n') c = '\n'; else if (c == 'r') c = '\r'; else if (c == 't') c = '\t'; else if (c == 'b') c = '\b'; else if (c == 'f') c = '\f';
        add(&t, &c, 1);
    }
    if (**p) (*p)++;
    *n = t.n;
    return t.p;
}
static char *a_text(const char **p) { size_t n; return a_text_of(p, &n); }
static uint64_t failed(const char *why) {
    answer.n = 0;
    adds(&answer, why);
    return (uint64_t)1 << 63 | answer.n;
}

void lynt_begin(void) {
    for (int i = 0; i < kept_n; i++) { free(kept[i].key); free(kept[i].value); }
    kept_n = 0;
    for (int i = 0; i < sent_n; i++) { free(sent[i].name); free(sent[i].data); }
    sent_n = 0;
    account = 0;
    mails.n = 0;
    if (db) sqlite3_close(db);
    db = NULL;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) abort();
    const char *dir = getenv("LYN_MIGRATIONS");
    struct dirent **names = NULL;
    int n = dir && *dir ? scandir(dir, &names, NULL, alphasort) : 0;
    for (int i = 0; i < n; i++) {
        size_t k = strlen(names[i]->d_name);
        char path[4096], *why = NULL;
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]->d_name);
        free(names[i]);
        if (k < 5 || strcmp(path + strlen(path) - 4, ".sql") != 0) continue;
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        Text sql = {0};
        char line[8192];
        while (fgets(line, sizeof(line), f)) { if (strncasecmp(line, "-- down", 7) == 0) break; adds(&sql, line); }
        fclose(f);
        if (sql.p && sqlite3_exec(db, sql.p, NULL, NULL, &why) != SQLITE_OK) { fprintf(stderr, "%s: %s\n", path, why ? why : ""); abort(); }
        free(sql.p);
    }
    free(names);
}

static void one_value(sqlite3_stmt *st, int i) {
    char b[64];
    switch (sqlite3_column_type(st, i)) {
        case SQLITE_NULL: adds(&answer, "null"); break;
        case SQLITE_INTEGER: snprintf(b, sizeof(b), "%lld", (long long)sqlite3_column_int64(st, i)); adds(&answer, b); break;
        case SQLITE_FLOAT: snprintf(b, sizeof(b), "%.17g", sqlite3_column_double(st, i)); adds(&answer, b); break;
        case SQLITE_BLOB: { /* a Vec<u8> */
            const unsigned char *s = (const unsigned char *)sqlite3_column_blob(st, i);
            adds(&answer, "[");
            for (int k = 0; k < sqlite3_column_bytes(st, i); k++) { snprintf(b, sizeof(b), k ? ",%u" : "%u", s[k]); adds(&answer, b); }
            adds(&answer, "]");
            break;
        }
        default: add_json(&answer, (const char *)sqlite3_column_text(st, i), (size_t)sqlite3_column_bytes(st, i));
    }
}
static int adds_a_row(const char *sql) {
    for (; *sql; sql++) if (strncasecmp(sql, "INSERT", 6) == 0 || strncasecmp(sql, "REPLACE", 7) == 0) return 1;
    return 0;
}
static uint64_t ask_db(uint32_t what, const char *p) {
    if (!db) lynt_begin();
    if (what >= 12 && what <= 14) return sqlite3_exec(db, what == 12 ? "BEGIN" : what == 13 ? "COMMIT" : "ROLLBACK", NULL, NULL, NULL) == SQLITE_OK ? 0 : failed(sqlite3_errmsg(db));
    p++;
    char *sql = a_text(&p);
    const char *rest = sql;
    sqlite3_stmt *st = NULL;
    int rows = 0, r = SQLITE_DONE;
    Text flat = {0};
    again:
    if (sqlite3_prepare_v2(db, rest, -1, &st, &rest) != SQLITE_OK) { free(sql); return failed(sqlite3_errmsg(db)); }
    if (*p == ',') p++;
    if (*p == '[') p++;
    for (int i = 1; st && *p && *p != ']'; i++) {
        if (*p == '"') { size_t n; char *s = a_text_of(&p, &n); sqlite3_bind_text(st, i, s, (int)n, SQLITE_TRANSIENT); free(s); }
        else if (*p == '{') { /* {"bytes":"<hex>"} */
            p += 9;
            size_t n;
            char *s = a_text_of(&p, &n);
            for (size_t k = 0; k < n / 2; k++) { unsigned v = 0; sscanf(s + 2 * k, "%2x", &v); s[k] = (char)v; }
            sqlite3_bind_blob(st, i, s, (int)(n / 2), SQLITE_TRANSIENT);
            free(s);
            p++;
        }
        else if (*p == 'n') { sqlite3_bind_null(st, i); p += 4; }
        else {
            size_t n = strcspn(p, ",]");
            char b[64];
            snprintf(b, sizeof(b), "%.*s", (int)n, p);
            if (strpbrk(b, ".eE")) sqlite3_bind_double(st, i, strtod(b, NULL)); else sqlite3_bind_int64(st, i, strtoll(b, NULL, 10));
            p += n;
        }
        if (*p == ',') p++;
    }
    answer.n = 0;
    adds(&answer, "[");
    while (st && (r = sqlite3_step(st)) == SQLITE_ROW) {
        if (what == 11 || (what > 14 && rows)) { rows++; continue; }
        if (rows++) adds(&answer, ",");
        if (what == 16) { one_value(st, 0); continue; }
        for (int i = 0; i < sqlite3_column_count(st); i++) {
            adds(&answer, i ? "," : "{");
            add_json(&answer, sqlite3_column_name(st, i), strlen(sqlite3_column_name(st, i)));
            adds(&answer, ":");
            const size_t at = answer.n;
            one_value(st, i);
            if (sqlite3_column_count(st) == 1) { adds(&flat, rows > 1 ? "," : "1["); add(&flat, answer.p + at, answer.n - at); }
        }
        adds(&answer, "}");
    }
    if (r != SQLITE_DONE) { failed(sqlite3_errmsg(db)); sqlite3_finalize(st); free(sql); return (uint64_t)1 << 63 | answer.n; }
    sqlite3_finalize(st);
    st = NULL;
    if (what == 11 && *(rest + strspn(rest, " \r\n\t;"))) goto again; /* several statements */
    if (what == 11) { char b[80]; snprintf(b, sizeof(b), "%d,%lld", sqlite3_changes(db), adds_a_row(sql) ? (long long)sqlite3_last_insert_rowid(db) : 0LL); adds(&answer, b); }
    adds(&answer, "]");
    free(sql);
    if (flat.n) { /* one column: as plain values, too */
        adds(&flat, "]\n");
        add(&flat, answer.p, answer.n);
        answer.n = 0;
        add(&answer, flat.p, flat.n);
        free(flat.p);
    }
    return answer.n;
}

static uint64_t say(const char *s) { answer.n = 0; adds(&answer, s); return answer.n; }
static uint64_t say_text(const char *s) { answer.n = 0; add_json(&answer, s, strlen(s)); return answer.n; }
static Pair *find(int area, const char *key, int make) {
    char k[600];
    snprintf(k, sizeof(k), "%d:%s", area, key);
    for (int i = 0; i < kept_n; i++) if (strcmp(kept[i].key, k) == 0) return &kept[i];
    if (!make || kept_n == 512) return NULL;
    kept[kept_n].key = strdup(k);
    kept[kept_n].value = NULL;
    return &kept[kept_n++];
}

/* 118 the name of a file, 119 its bytes: then it is there as a form would bring it */
static uint64_t make_file(uint32_t what, const uint8_t *in, size_t n) {
    if (what == 118) {
        if (sent_n == 64) return failed("A test has at most 64 files");
        sent[sent_n].name = strndup((const char *)in, n);
        sent[sent_n].data = NULL;
        sent[sent_n++].n = 0;
        return say("true");
    }
    const int i = sent_n - 1;
    sent[i].data = malloc(n + 1);
    memcpy(sent[i].data, in, n);
    sent[i].n = n;
    char b[120];
    answer.n = 0;
    adds(&answer, "{\"name\":");
    add_json(&answer, sent[i].name, strlen(sent[i].name));
    snprintf(b, sizeof(b), ",\"kind\":\"%s\",\"size\":%zu,\"at\":%d}", lyn_kind_of(in, n), n, i);
    adds(&answer, b);
    return answer.n;
}
/* 110 to 113 are those of server/lyn_upload.c; what is stored is remembered like other files of a test */
static uint64_t ask_file(uint32_t what, const char *p) {
    const long i = strtol(p, (char **)&p, 10);
    if (i < 0 || i >= sent_n || !sent[i].data) return failed("This file isn't there");
    if (what == 110) { answer.n = 0; add(&answer, (const char *)sent[i].data, sent[i].n); return answer.n; }
    const char *kind = lyn_kind_of(sent[i].data, sent[i].n);
    char ending[12], path[1200];
    lyn_kind_ending(kind, sent[i].name, ending);
    if (what == 113) { answer.n = 0; adds(&answer, ending); return answer.n; }
    if (*p == ',') p++;
    char *to = a_text(&p);
    if (what == 111) snprintf(path, sizeof(path), "%.1000s%s%032d.%s", to, *to ? "/" : "", kept_n, ending); else snprintf(path, sizeof(path), "%.1000s", to);
    free(to);
    if (!*path || strstr(path, "..")) return failed("No path leads out of storage/");
    Pair *k = find(8, path, 1);
    Text t = {0};
    if (strncmp(kind, "text/", 5) == 0) add_json(&t, (const char *)sent[i].data, sent[i].n); else adds(&t, "\"\"");
    if (k) { free(k->value); k->value = t.p; }
    answer.n = 0;
    adds(&answer, path);
    return answer.n;
}

uint64_t lynt_ask(uint32_t what, const uint8_t *in, size_t n) {
    if (what >= 118) return make_file(what, in, n);
    Text t = {0};
    add(&t, (const char *)in, n);
    if (what >= 10 && what < 20) { uint64_t r = ask_db(what, t.p); free(t.p); return r; }
    const char *p = t.p + 1;
    if (what >= 110) { uint64_t r = ask_file(what, p); free(t.p); return r; }
    char *a = *p == '"' ? a_text(&p) : strdup("");
    if (*p == ',') p++;
    char *end = t.p + t.n - 1; /* the ] */
    *end = 0;
    const int area = (int)what / 10;
    Pair *k;
    uint64_t r = 0;
    char b[64];
    switch (what) {
        case 22: r = failed("Page.redirect ends the function: this test asked for it"); break;
        case 23: r = failed("Page.not_found ends the function: this test asked for it"); break;
        case 30: case 31: case 32: case 34: case 35: case 99: r = say_text(what == 99 && getenv(a) ? getenv(a) : ""); break;
        case 33: r = say_text("GET"); break;
        case 40:
            if (!account || !db) { r = say("null"); break; }
            snprintf(b, sizeof(b), "[\"SELECT * FROM users WHERE id = ?\",[%lld]]", account);
            if ((r = ask_db(15, b)) >> 63) break;
            if (answer.n > 2) { memmove(answer.p, answer.p + 1, answer.n - 2); answer.n -= 2; answer.p[answer.n] = 0; r = answer.n; } else r = say("null");
            break;
        case 41: account = strtoll(t.p + 1, NULL, 10); r = say("true"); break;
        case 42: account = 0; break;
        case 43: r = say("false"); break;
        case 44: { char h[600]; snprintf(h, sizeof(h), "test:%s", a); r = say_text(h); break; }
        case 45: { char *h = a_text(&p); r = say(strncmp(h, "test:", 5) == 0 && strcmp(h + 5, a) == 0 ? "true" : "false"); free(h); break; }
        case 49: { static unsigned made; snprintf(b, sizeof(b), "secret%u", ++made); r = say_text(b); break; }
        case 47: r = say(""); break;
        case 48: r = say(account ? "true" : "false"); break;
        case 50: case 60: case 81: k = find(area, a, 0); r = say(k && k->value ? k->value : "null"); break;
        case 61: { char *c = strrchr(p, ','); if (c) *c = 0; } /* fall through */
        case 51: case 80: k = find(area, a, 1); if (k) { free(k->value); k->value = strdup(p); } r = say("true"); break;
        case 52: case 62: case 82: k = find(area, a, 0); if (k) { free(k->value); k->value = NULL; } r = say(k ? "true" : "false"); break;
        case 63: k = find(area, a, 1); if (k) { snprintf(b, sizeof(b), "%lld", (k->value ? strtoll(k->value, NULL, 10) : 0) + strtoll(p, NULL, 10)); free(k->value); k->value = strdup(b); r = say(b); } break;
        case 70: {
            char *subject = a_text(&p), *text;
            if (*p == ',') p++;
            text = a_text(&p);
            Text m = {0};
            adds(&m, a); adds(&m, ": "); adds(&m, subject); adds(&m, ": "); adds(&m, text);
            if (mails.n) adds(&mails, ",");
            add_json(&mails, m.p, m.n);
            free(m.p); free(subject); free(text);
            r = say("true");
            break;
        }
        case 79: answer.n = 0; adds(&answer, "["); if (mails.n) adds(&answer, mails.p); adds(&answer, "]"); r = answer.n; break;
        case 83: r = say_text(a); break;
        case 95: r = say("1"); break;
        case 98: fprintf(stderr, "%s\n", a); break;
        default: break;
    }
    free(a);
    free(t.p);
    return r;
}
void lynt_answer(uint8_t *p, size_t n) { if (n <= answer.n) memcpy(p, answer.p, n); }
