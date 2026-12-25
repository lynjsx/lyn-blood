/* The rules of docs/validation.md */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_validate.h"
#include "lyn_runtime.h"
#include "lyn_ascii.h"

#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <regex.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MOST_DEPTH = 32, MOST_PLACES = 10000, REGEX_READS = 10000 };

/* ---------------- What a value is ---------------- */

static bool is_valid_email(const char *s) {
    if (!*s || strlen(s) > 254) return false;
    for (const char *p = s; *p; p++) if ((unsigned char)*p <= ' ' || *p == 0x7f || strchr("<>,;\"", *p)) return false; /* one address, nothing else */
    const char *at = strchr(s, '@');
    if (!at || at == s || strchr(at + 1, '@')) return false;
    const char *dot = strchr(at + 1, '.');
    return dot && dot > at + 1 && dot[1] != '\0';
}

/* 12, -3.5, .5: what a person writes for a number. Not 1e5, 0x10, inf or nan */
static bool is_numeric_str(const char *s) {
    int digits = 0;
    if (*s == '-' || *s == '+') s++;
    for (; isdigit((unsigned char)*s); s++) digits++;
    if (*s == '.') for (s++; isdigit((unsigned char)*s); s++) digits++;
    return digits && !*s;
}

/* A whole number that the database keeps as it is */
static bool is_whole_str(const char *s) {
    if (!is_numeric_str(s) || strchr(s, '.')) return false;
    errno = 0;
    strtoll(s, NULL, 10);
    return errno != ERANGE;
}

static size_t characters(const char *s) {
    size_t n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}

/* "a,b,c" holds v; blanks around them don't count */
static bool one_of(const char *list, const char *v) {
    size_t n = strlen(v);
    for (const char *p = list;;) {
        size_t l = strcspn(p, ","), a = 0, b = l;
        if (l == n && memcmp(p, v, n) == 0) return true;
        while (a < b && p[a] == ' ') a++;
        while (b > a && p[b - 1] == ' ') b--;
        if (b - a == n && memcmp(p + a, v, n) == 0) return true;
        if (!p[l]) return false;
        p += l + 1;
    }
}

static bool is_uuid(const char *s) {
    for (int i = 0; i < 36; i++) {
        bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? s[i] != '-' : !isxdigit((unsigned char)s[i])) return false; /* (also the end) */
    }
    return !s[36] && s[14] >= '1' && s[14] <= '8' && strchr("89abAB", s[19]);
}

static bool is_ip(const char *s) {
    unsigned char b[16];
    return strlen(s) < 46 && (inet_pton(AF_INET, s, b) == 1 || inet_pton(AF_INET6, s, b) == 1);
}

static bool is_slug(const char *s) {
    if (!islower((unsigned char)*s) && !isdigit((unsigned char)*s)) return false;
    for (; *s; s++) if (*s == '-' ? !s[1] || s[1] == '-' : !(*s >= 'a' && *s <= 'z') && !isdigit((unsigned char)*s)) return false;
    return true;
}

/* Is this a letter of some alphabet? Signs, digits, spaces and pictures aren't; marks on a letter are. Without tables of
 * Unicode: the blocks that hold no letters are left out. */
static bool is_letter(uint32_t c) {
    if (c < 0x80) return isalpha((int)c) != 0;
    if (c < 0xC0) return c == 0xAA || c == 0xB5 || c == 0xBA;
    if (c == 0xD7 || c == 0xF7) return false;
    static const uint32_t NOT[][2] = {{0x37E, 0x37E}, {0x387, 0x387}, {0x589, 0x58A}, {0x5BE, 0x5BE}, {0x5F3, 0x5F4}, {0x600, 0x60F}, {0x61B, 0x61F}, {0x660, 0x66D}, {0x6D4, 0x6D4}, {0x6F0, 0x6F9},
        {0x7C0, 0x7C9}, {0x964, 0x96F}, {0x9E6, 0x9EF}, {0xA66, 0xA6F}, {0xAE6, 0xAEF}, {0xB66, 0xB6F}, {0xBE6, 0xBFA}, {0xC66, 0xC6F}, {0xCE6, 0xCEF}, {0xD66, 0xD79}, {0xE3F, 0xE3F}, {0xE4F, 0xE5B},
        {0xED0, 0xED9}, {0x1040, 0x104F}, {0x1360, 0x137C}, {0x17D4, 0x17F9}, {0x1800, 0x1819}, {0x2000, 0x2070}, {0x2074, 0x207E}, {0x2080, 0x208E}, {0x20A0, 0x20CF}, {0x2100, 0x2BFF}, {0x2E00, 0x2E5F},
        {0x3000, 0x3004}, {0x3007, 0x3030}, {0x303D, 0x303F}, {0x30FB, 0x30FB}, {0x3200, 0x33FF}, {0x4DC0, 0x4DFF}, {0xA620, 0xA629}, {0xD800, 0xF8FF}, {0xFE10, 0xFE1F}, {0xFE30, 0xFE6F}, {0xFEFF, 0xFF20},
        {0xFF3B, 0xFF40}, {0xFF5B, 0xFF65}, {0xFFE0, 0xFFFF}, {0x1F000, 0x1FBFF}, {0xE0000, 0x10FFFF}};
    for (size_t i = 0; i < sizeof(NOT) / sizeof(NOT[0]); i++) if (c >= NOT[i][0] && c <= NOT[i][1]) return false;
    return true;
}

static bool is_digit_anywhere(uint32_t c) {
    static const uint32_t ZERO[] = {0x30, 0x660, 0x6F0, 0x7C0, 0x966, 0x9E6, 0xA66, 0xAE6, 0xB66, 0xBE6, 0xC66, 0xCE6, 0xD66, 0xE50, 0xED0, 0x1040, 0x17E0, 0x1810, 0xFF10};
    for (size_t i = 0; i < sizeof(ZERO) / sizeof(ZERO[0]); i++) if (c >= ZERO[i] && c <= ZERO[i] + 9) return true;
    return false;
}

static bool only_letters(const char *s, bool digits) {
    const unsigned char *p = (const unsigned char *)s;
    if (!*p) return false;
    while (*p) {
        int n = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0;
        if (!n) return false;
        uint32_t c = n == 1 ? *p : *p & (0xFFu >> (n + 1));
        for (int i = 1; i < n; i++) { if ((p[i] & 0xC0) != 0x80) return false; c = (c << 6) | (p[i] & 0x3F); }
        if (!is_letter(c) && !(digits && is_digit_anywhere(c))) return false;
        p += n;
    }
    return true;
}

static bool two(const char **p, int *out) {
    if (!isdigit((unsigned char)(*p)[0]) || !isdigit((unsigned char)(*p)[1])) return false;
    *out = ((*p)[0] - '0') * 10 + ((*p)[1] - '0');
    *p += 2;
    return true;
}

/* 2026-12-30, 2026-12-30 08:15, 2026-12-30T08:15:30.5Z, ...+02:00: days and times that exist */
static bool is_date(const char *s) {
    static const int DAYS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int c, y, m, d, h, min, sec;
    if (strlen(s) > 100 || !two(&s, &c) || !two(&s, &y) || *s++ != '-' || !two(&s, &m) || *s++ != '-' || !two(&s, &d)) return false;
    y += c * 100;
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (m < 1 || m > 12 || d < 1 || d > DAYS[m - 1] + (m == 2 && leap)) return false;
    if (!*s) return true;
    if ((*s != 'T' && *s != ' ') || (s++, !two(&s, &h)) || *s++ != ':' || !two(&s, &min) || h > 23 || min > 59) return false;
    if (*s == ':') {
        s++;
        if (!two(&s, &sec) || sec > 59) return false;
        if (*s == '.') { if (!isdigit((unsigned char)*++s)) return false; while (isdigit((unsigned char)*s)) s++; }
    }
    if (*s == 'Z') return !s[1];
    if (*s == '+' || *s == '-') {
        s++;
        if (!two(&s, &h) || h > 15) return false;
        if (*s == ':') s++;
        return two(&s, &min) && min < 60 && !*s;
    }
    return !*s;
}

/* "/^[a-z]+$/i" as POSIX writes it; \d \w \s and their opposites are put in words. 1 it matches, 0 it doesn't, -1 no pattern */
static int matches(const char *pattern, const char *value) {
    char open = *pattern, shut = open == '(' ? ')' : open == '{' ? '}' : open == '[' ? ']' : open;
    if (!open || isalnum((unsigned char)open) || isspace((unsigned char)open) || open == '\\') return -1;
    const char *end = strrchr(pattern + 1, shut);
    if (!end) return -1;
    int flags = REG_EXTENDED | REG_NOSUB;
    for (const char *f = end + 1; *f; f++) {
        if (*f == 'i') flags |= REG_ICASE;
        else if (*f != 'u' && !isspace((unsigned char)*f)) return -1;
    }
    LynBuf b;
    lynbuf_init(&b);
    bool set = false; /* inside [...] */
    for (const char *p = pattern + 1; p < end; p++) {
        if (*p == '[' && !set) { set = true; lynbuf_putc(&b, *p); if (p + 1 < end && p[1] == '^') lynbuf_putc(&b, *++p); if (p + 1 < end && p[1] == ']') lynbuf_putc(&b, *++p); continue; }
        if (*p == ']') set = false;
        if (*p != '\\' || p + 1 >= end) { lynbuf_putc(&b, *p); continue; }
        char k = *++p;
        const char *in = k == 'd' ? "0-9" : k == 'w' ? "A-Za-z0-9_" : k == 's' ? "[:space:]" : NULL;
        const char *out = k == 'D' ? "[^0-9]" : k == 'W' ? "[^A-Za-z0-9_]" : k == 'S' ? "[^[:space:]]" : NULL;
        if (in) lynbuf_appendf(&b, set ? "%s" : "[%s]", in);
        else if (out && !set) lynbuf_puts(&b, out);
        else if (isalnum((unsigned char)k)) { lynbuf_free(&b); return -1; } /* \b, \p{L}, \1: POSIX has no such thing */
        else if (set) lynbuf_putc(&b, k);
        else { lynbuf_putc(&b, '\\'); lynbuf_putc(&b, k); }
    }
    regex_t re;
    int rc = b.data ? regcomp(&re, b.data, flags) : 1;
    lynbuf_free(&b);
    if (rc != 0) return -1;
    rc = strlen(value) <= REGEX_READS && regexec(&re, value, 0, NULL, 0) == 0;
    regfree(&re);
    return rc;
}

/* ---------------- Rules ---------------- */

typedef struct {
    LynDb        *db;
    const LynVal *data;
    LynVal       *errors, *values;
} Check;

static void add_err(Check *c, const char *field, const char *msg) {
    LynVal *arr = lyn_obj_get(c->errors, field);
    if (!arr) { arr = lyn_arr(); lyn_obj_set(c->errors, field, arr); }
    lyn_arr_push(arr, lyn_str(msg));
}

/* "a.b.0": one step at a time; a key that is written with a dot counts first */
static const LynVal *at_path(const LynVal *v, const char *path) {
    for (int depth = 0; v && depth < MOST_DEPTH; depth++) {
        if (v->type == LYN_OBJ && lyn_obj_has(v, path)) return lyn_obj_get(v, path);
        size_t n = strcspn(path, ".");
        char *key = lyn_strndup(path, n), *end = NULL;
        const LynVal *next = NULL;
        if (v->type == LYN_OBJ) next = lyn_obj_get(v, key);
        else if (v->type == LYN_ARR && isdigit((unsigned char)*key)) { unsigned long i = strtoul(key, &end, 10); if (!*end) next = lyn_arr_get(v, i); }
        free(key);
        if (!path[n]) return next;
        v = next;
        path += n + 1;
    }
    return NULL;
}

/* Puts a checked value where it was */
static void put_path(LynVal *into, const LynVal *from, const char *path, const LynVal *v) {
    if (from && from->type == LYN_OBJ && lyn_obj_has(from, path)) { lyn_obj_set(into, path, lyn_clone(v)); return; }
    size_t n = strcspn(path, ".");
    char *key = lyn_strndup(path, n);
    const LynVal *src = from && from->type == LYN_ARR ? lyn_arr_get(from, strtoul(key, NULL, 10)) : lyn_obj_get(from, key);
    bool list = into->type == LYN_ARR;
    size_t at = list ? strtoul(key, NULL, 10) : 0;
    if (list && at > lyn_arr_len(from)) { free(key); return; }
    while (list && lyn_arr_len(into) <= at) lyn_arr_push(into, lyn_null());
    LynVal *have = list ? lyn_arr_get(into, at) : lyn_obj_get(into, key), *put = NULL;
    if (!path[n]) put = lyn_clone(v);
    else if (!have || (have->type != LYN_OBJ && have->type != LYN_ARR)) put = src && src->type == LYN_ARR ? lyn_arr() : lyn_obj();
    if (put && list) lyn_arr_set(into, at, put);
    else if (put) lyn_obj_set(into, key, put);
    if (path[n]) put_path(list ? lyn_arr_get(into, at) : lyn_obj_get(into, key), src, path + n + 1, v);
    free(key);
}

static bool has_rule(const LynVal *rules, const char *name) {
    size_t n = strlen(name);
    for (size_t i = 0; i < lyn_arr_len(rules); i++) {
        const char *r = lyn_as_str(lyn_arr_get(rules, i), "");
        if (strncmp(r, name, n) == 0 && (!r[n] || r[n] == ':')) return true;
    }
    return false;
}

/* "required|regex:/a|b/i|max:5": the | between the signs of a pattern is the pattern's */
static LynVal *split_rules(const char *text) {
    LynVal *out = lyn_arr();
    for (const char *p = text; *p;) {
        while (isspace((unsigned char)*p)) p++;
        const char *s = p;
        if (lyn_strncasecmp(p, "regex:", 6) == 0 && p[6]) {
            char open = p[6], shut = open == '(' ? ')' : open == '{' ? '}' : open == '[' ? ']' : open;
            int deep = 1;
            const char *q = p + 7;
            for (; *q; q++) {
                if (*q == '\\' && q[1]) { q++; continue; }
                if (*q == shut && --deep == 0) break;
                if (*q == open && open != shut) deep++;
            }
            p = *q ? q + 1 : q;
        }
        p += strcspn(p, "|");
        const char *e = p;
        while (e > s && isspace((unsigned char)e[-1])) e--;
        if (e > s) {
            char *r = lyn_strndup(s, (size_t)(e - s));
            for (char *k = r; *k && *k != ':'; k++) *k = (char)tolower((unsigned char)*k);
            lyn_arr_push(out, lyn_str(r));
            free(r);
        }
        if (*p) p++;
    }
    return out;
}

/* "users,email,7,id": is there a row? 1 yes, 0 no, -1 it can't be asked */
static int in_table(Check *c, const char *arg, const char *field, const LynVal *v) {
    char *part[4] = {NULL, NULL, NULL, NULL};
    int n = 0, found = -1;
    for (const char *p = arg; n < 4; n++) {
        size_t l = strcspn(p, ",");
        char *one = lyn_strndup(p, l);
        part[n] = lyn_trim_alloc(one);
        free(one);
        if (!p[l]) { n++; break; }
        p += l + 1;
    }
    const char *last = strrchr(field, '.');
    if (c->db && part[0] && *part[0]) {
        char *t = lyn_db_quote(c->db, part[0]), *col = lyn_db_quote(c->db, part[1] && *part[1] ? part[1] : last ? last + 1 : field), *id = lyn_db_quote(c->db, part[3] && *part[3] ? part[3] : "id");
        bool but = part[2] && *part[2];
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_appendf(&b, "SELECT 1 AS there FROM %s WHERE %s = ?", t, col);
        LynVal *p = lyn_arr();
        lyn_arr_push(p, lyn_clone(v));
        if (but) { lynbuf_appendf(&b, " AND %s <> ?", id); lyn_arr_push(p, is_whole_str(part[2]) ? lyn_int(strtoll(part[2], NULL, 10)) : lyn_str(part[2])); }
        lynbuf_puts(&b, " LIMIT 1");
        LynVal *rows = lyn_db_try(c->db, b.data, p);
        if (rows) found = lyn_arr_len(rows) > 0;
        lyn_free(rows); lyn_free(p); lynbuf_free(&b);
        free(t); free(col); free(id);
    }
    for (int i = 0; i < 4; i++) free(part[i]);
    return found;
}

/* The size that min, max and between compare: of a number its value, of text its characters, of a list its items */
static double size_of(const LynVal *v, const char *text, bool number, const char **unit) {
    *unit = "";
    if (v && v->type == LYN_ARR) { *unit = " items"; return (double)lyn_arr_len(v); }
    if (v && (v->type == LYN_INT || v->type == LYN_DOUBLE)) return lyn_to_double(v);
    if (number && is_numeric_str(text)) return strtod(text, NULL);
    *unit = " characters";
    return (double)characters(text);
}

/* One rule for one value; false: nothing after it counts */
static bool check_rule(Check *c, const char *field, const char *rule, const LynVal *v, const char *text, bool empty, bool number) {
    char msg[300];
    const char *arg = strchr(rule, ':'), *unit;
    size_t rl = arg ? (size_t)(arg - rule) : strlen(rule);
    if (arg) arg++;
#define RULE(n) (rl == strlen(n) && strncmp(rule, n, rl) == 0)
#define NO(text_) do { add_err(c, field, text_); return true; } while (0)
    if (RULE("nullable") || RULE("sometimes")) return true;
    if (RULE("required")) { if (empty) { add_err(c, field, "This field is required."); return false; } return true; }
    if (RULE("confirmed") || ((RULE("same") || RULE("different")) && arg)) {
        char *other = lyn_fmt(RULE("confirmed") ? "%s_confirmation" : "%s", RULE("confirmed") ? field : arg);
        const LynVal *o = at_path(c->data, other);
        bool eq = o && v ? lyn_equal(o, v) : (!o || o->type == LYN_NULL) && (!v || v->type == LYN_NULL);
        if (RULE("confirmed") && !eq) add_err(c, field, "The confirmation does not match.");
        else if (RULE("same") && !eq) { snprintf(msg, sizeof(msg), "Must be the same as %.100s.", arg); add_err(c, field, msg); }
        else if (RULE("different") && eq) { snprintf(msg, sizeof(msg), "Must be different from %.100s.", arg); add_err(c, field, msg); }
        if (!lyn_cur_rc()) free(other);
        return true;
    }
    if (empty) { /* only "required" minds, and a rule that doesn't exist */
        static const char *const KNOWN[] = {"email", "numeric", "float", "integer", "int", "url", "min", "max", "between", "in", "not_in", "regex", "string", "bool", "boolean", "array", "uuid", "ip", "alpha", "alpha_num", "slug", "date", "unique", "exists", NULL};
        for (int i = 0; KNOWN[i]; i++) if (RULE(KNOWN[i])) return true;
    }
    bool is_text = v && v->type == LYN_STR, scalar = v && v->type != LYN_ARR && v->type != LYN_OBJ;
    if (RULE("string")) { if (!is_text) NO("Must be text."); }
    else if (RULE("array")) { if (!v || v->type != LYN_ARR) NO("Must be a list."); }
    else if (RULE("bool") || RULE("boolean")) {
        bool ok = v && (v->type == LYN_BOOL || (v->type == LYN_INT && (v->u.i == 0 || v->u.i == 1)) || (is_text && one_of("0,1,true,false", text)));
        if (!ok) NO("Must be true or false.");
    }
    else if (RULE("email")) { if (!is_text || !is_valid_email(text)) NO("Must be a valid email address."); }
    else if (RULE("numeric") || RULE("float")) { if (!scalar || v->type == LYN_BOOL || (is_text && !is_numeric_str(text))) NO("Must be a number."); }
    else if (RULE("integer") || RULE("int")) {
        bool ok = v && (v->type == LYN_INT || (v->type == LYN_DOUBLE && v->u.d == floor(v->u.d) && fabs(v->u.d) <= 9007199254740991.0) || (is_text && is_whole_str(text)));
        if (!ok) NO("Must be a whole number.");
    } else if (RULE("url")) {
        if (!is_text || (lyn_strncasecmp(text, "http://", 7) && lyn_strncasecmp(text, "https://", 8)) || !strstr(text, "://")[3] || strchr("/?#", strstr(text, "://")[3]) || strpbrk(text, " \"<>\\\t\r\n"))
            NO("Must be a valid http(s) URL.");
    }
    else if (RULE("uuid")) { if (!is_text || !is_uuid(text)) NO("Must be a valid UUID."); }
    else if (RULE("ip")) { if (!is_text || !is_ip(text)) NO("Must be a valid IP address."); }
    else if (RULE("alpha")) { if (!is_text || !only_letters(text, false)) NO("May only have letters."); }
    else if (RULE("alpha_num")) { if (!scalar || !only_letters(text, true)) NO("May only have letters and digits."); }
    else if (RULE("slug")) { if (!is_text || !is_slug(text)) NO("May only have small letters, digits and single dashes between them."); }
    else if (RULE("date")) { if (!is_text || !is_date(text)) NO("Must be a date that exists, such as 2026-12-30."); }
    else if (RULE("regex") && arg) {
        int m = matches(arg, text);
        if (m < 0) { fprintf(stderr, "[lyn] validation of \"%s\": the pattern %.200s can't be used (POSIX extended patterns, with \\d \\w \\s)\n", field, arg); NO("Can't be checked."); }
        if (!m || !scalar) NO("Has the wrong format.");
    }
    else if ((RULE("min") || RULE("max")) && arg && is_numeric_str(arg)) {
        if (v && v->type == LYN_OBJ) NO("Must be a single value.");
        if (number && is_text && !is_numeric_str(text)) return true; /* "Must be a number." is said already */
        double lim = strtod(arg, NULL), have = size_of(v, text, number, &unit);
        bool low = RULE("min") && have < lim, high = RULE("max") && have > lim;
        if (low || high) { snprintf(msg, sizeof(msg), "Must be at %s %.60s%s.", low ? "least" : "most", arg, unit); add_err(c, field, msg); }
    }
    else if (RULE("between") && arg) {
        char *a = lyn_strndup(arg, strcspn(arg, ",")), *at = lyn_trim_alloc(a), *bt = lyn_trim_alloc(arg[strcspn(arg, ",")] ? strchr(arg, ',') + 1 : "");
        bool fine = is_numeric_str(at) && is_numeric_str(bt);
        if (!fine) add_err(c, field, "Unknown rule \"between\": it needs two numbers, between:1,10.");
        else if (v && v->type == LYN_OBJ) add_err(c, field, "Must be a single value.");
        else if (!(number && is_text && !is_numeric_str(text))) {
            double have = size_of(v, text, number, &unit);
            if (have < strtod(at, NULL) || have > strtod(bt, NULL)) { snprintf(msg, sizeof(msg), "Must be between %.60s and %.60s%s.", at, bt, unit); add_err(c, field, msg); }
        }
        free(a); free(at); free(bt);
    }
    else if (RULE("in") && arg) { if (!scalar || !one_of(arg, text)) NO("Invalid selection."); }
    else if (RULE("not_in") && arg) { if (!scalar || one_of(arg, text)) NO("Invalid selection."); }
    else if ((RULE("unique") || RULE("exists")) && arg) {
        if (!scalar) NO("Must be a single value.");
        int there = in_table(c, arg, field, v);
        if (there < 0) { fprintf(stderr, "[lyn] validation of \"%s\": %.200s can't be asked of the database\n", field, rule); NO("Can't be checked now. Try again."); }
        if (RULE("unique") && there) NO("Is taken already.");
        if (RULE("exists") && !there) NO("Invalid selection.");
    }
    else {
        snprintf(msg, sizeof(msg), "Unknown rule \"%.80s\".", rule);
        fprintf(stderr, "[lyn] validation of \"%s\": unknown rule \"%s\"\n", field, rule);
        add_err(c, field, msg);
    }
    return true;
#undef RULE
#undef NO
}

static bool holds_nul(const LynVal *v) { return v && v->type == LYN_STR && memchr(v->u.s.ptr, '\0', v->u.s.len) != NULL; }

static void check_field(Check *c, const char *field, const LynVal *rules) {
    const LynVal *v = at_path(c->data, field);
    if (!v && has_rule(rules, "sometimes")) return;
    char *text = v ? lyn_to_cstr_alloc(v) : lyn_strdup("");
    if (v) put_path(c->values, c->data, field, v);
    bool empty = !v || v->type == LYN_NULL || (v->type == LYN_STR && !v->u.s.len) || (v->type == LYN_ARR && !lyn_arr_len(v)) || (v->type == LYN_OBJ && !v->u.o.len);
    if (v && v->type == LYN_STR && has_rule(rules, "required") && !empty) empty = strspn(text, " \t\r\n\v\f") == strlen(text) && !holds_nul(v);
    bool number = (v && (v->type == LYN_INT || v->type == LYN_DOUBLE)) || has_rule(rules, "numeric") || has_rule(rules, "integer") || has_rule(rules, "int") || has_rule(rules, "float");
    if (holds_nul(v)) add_err(c, field, "Has a character that can't be used."); /* C reads a text only up to there */
    else if (empty && has_rule(rules, "nullable") && !has_rule(rules, "required")) {}
    else for (size_t i = 0; i < lyn_arr_len(rules); i++) if (!check_rule(c, field, lyn_as_str(lyn_arr_get(rules, i), ""), v, text, empty, number)) break;
    free(text);
}

/* items.*.qty: once for each of them. A list that isn't there: when the field is required, that is an error */
static void each_place(Check *c, const char *field, const LynVal *rules, int depth, int *left) {
    const char *star = strstr(field, "*");
    while (star && ((star > field && star[-1] != '.') || (star[1] && star[1] != '.'))) star = strstr(star + 1, "*");
    if (!star || depth > MOST_DEPTH) { check_field(c, field, rules); return; }
    char *head = star == field ? lyn_strdup("") : lyn_strndup(field, (size_t)(star - field) - 1);
    const LynVal *v = *head ? at_path(c->data, head) : c->data;
    if (!v || v->type != LYN_ARR) {
        if (has_rule(rules, "required") && !has_rule(rules, "sometimes")) add_err(c, *head ? head : field, !v || v->type == LYN_NULL ? "This field is required." : "Must be a list.");
    } else for (size_t i = 0; i < lyn_arr_len(v); i++) {
        if (--*left < 0) { add_err(c, *head ? head : field, "Has too many items."); break; }
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_appendf(&b, "%s%s%zu%s", head, *head ? "." : "", i, star + 1);
        each_place(c, b.data, rules, depth + 1, left);
        lynbuf_free(&b);
    }
    free(head);
}

LynVal *lyn_validate_in(LynDb *db, const LynVal *data, const LynVal *rules) {
    LynVal *res = lyn_obj();
    Check c = {db, data, lyn_obj(), lyn_obj()};
    int left = MOST_PLACES;
    for (size_t i = 0; rules && rules->type == LYN_OBJ && i < rules->u.o.len; i++) {
        LynVal *list = split_rules(lyn_as_str(rules->u.o.entries[i].val, ""));
        const char *field = rules->u.o.entries[i].key;
        if (data && data->type == LYN_OBJ && lyn_obj_has(data, field)) check_field(&c, field, list);
        else each_place(&c, field, list, 0, &left);
        lyn_free(list);
    }
    lyn_obj_set_bool(res, "valid", c.errors->u.o.len == 0);
    lyn_obj_set(res, "errors", c.errors);
    lyn_obj_set(res, "values", c.values);
    return res;
}

LynVal *lyn_validate(const LynVal *data, const LynVal *rules) {
    LynReqCtx *rc = lyn_cur_rc();
    return lyn_validate_in(rc && rc->app ? rc->app->db : NULL, data, rules);
}

LynVal *(lyn_rules)(const char *field, ...) {
    LynVal *o = lyn_p(lyn_obj());
    va_list ap;
    va_start(ap, field);
    for (const char *f = field; f; f = va_arg(ap, const char *)) {
        const char *r = va_arg(ap, const char *);
        lyn_obj_set_str(o, f, r ? r : "");
        if (!r) break;
    }
    va_end(ap);
    return o;
}

LynVal *req_validate(const LynVal *data, const LynVal *rules) {
    LynVal *r = lyn_p(lyn_validate(data, rules));
    if (lyn_obj_get_bool(r, "valid", false)) return lyn_obj_get(r, "values");
    lyn_throw_invalid(r);
    return NULL;
}
