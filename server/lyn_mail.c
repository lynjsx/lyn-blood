/* Mails: the message, and the ways it goes out: SMTP with or without TLS, the HTTP API of a provider, a file, memory */
#define _POSIX_C_SOURCE 200809L
#include "lyn_mail.h"
#include "lyn_activity.h"
#include "lyn_client.h"
#include "lyn_core.h"
#include "lyn_crypto.h"
#include "lyn_net.h"
#include "lyn_runtime.h"
#include "lyn_names.h"
#include "lyn_ascii.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#undef mail_message
#undef mail_later

static bool no(char *why, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, cap, fmt, ap);
    va_end(ap);
    return false;
}

/* ---------------- Addresses ---------------- */

/* a@b.c: nothing in it that could end it early, in an SMTP command or in a list */
static bool address_ok(const char *s, size_t n) {
    const char *at = (const char *)memchr(s, '@', n);
    if (n < 3 || n > 254 || !at || at == s || at == s + n - 1 || memchr(at + 1, '@', n - (size_t)(at + 1 - s))) return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char)s[i] <= ' ' || s[i] == 0x7f || strchr("<>()[]\\,;:\"", s[i])) return false;
    return at[1] != '.' && at[1] != '-' && s[n - 1] != '.';
}

/* "=?utf-8?B?...?=" in words that are short enough, never within a letter */
static void encoded(LynBuf *b, const char *s) {
    for (size_t n = strlen(s), i = 0; i < n;) {
        size_t e = i + 45 < n ? i + 45 : n;
        while (e < n && e > i + 1 && ((unsigned char)s[e] & 0xc0) == 0x80) e--;
        char *enc = lyn_b64_encode((const uint8_t *)s + i, e - i, false);
        lynbuf_appendf(b, "%s=?utf-8?B?%s?=", i ? "\r\n " : "", enc);
        free(enc);
        i = e;
    }
}

static bool plain(const char *s) { for (; *s; s++) if ((unsigned char)*s < ' ' || (unsigned char)*s > '~') return false; return true; }

/* name <email>; the name in quotes or encoded where it has to be, so it stays a name */
static char *joined(const char *name, size_t nn, const char *email, size_t en) {
    LynBuf b;
    lynbuf_init(&b);
    char *n = lyn_strndup(name, nn);
    if (nn) {
        bool words = plain(n) && !strstr(n, "=?") && n[strspn(n, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 !#$%&'*+-/=?^_`{|}~")] == '\0';
        if (words) lynbuf_puts(&b, n);
        else if (!plain(n)) encoded(&b, n);
        else {
            lynbuf_putc(&b, '"');
            for (const char *p = n; *p; p++) { if (*p == '"' || *p == '\\') lynbuf_putc(&b, '\\'); lynbuf_putc(&b, *p); }
            lynbuf_putc(&b, '"');
        }
        lynbuf_puts(&b, " <");
    }
    lynbuf_append(&b, email, en);
    if (nn) lynbuf_putc(&b, '>');
    free(n);
    return lynbuf_steal(&b);
}

/* One recipient as somebody wrote it: as it stands in the head, and its bare address. false: it is none, or more than one */
static bool recipient(const char *s, char **shown, char **bare) {
    *shown = *bare = NULL;
    if (!s) return false;
    for (const char *p = s; *p; p++) if ((unsigned char)*p < ' ' || *p == 0x7f) return false;
    while (*s == ' ') s++;
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') n--;
    if (n && s[n - 1] == '>') {
        size_t open = n - 1;
        while (open && s[open] != '<') open--;
        if (s[open] != '<' || !address_ok(s + open + 1, n - open - 2)) return false;
        size_t nn = open;
        while (nn && s[nn - 1] == ' ') nn--;
        LynBuf name;
        lynbuf_init(&name);
        if (nn >= 2 && s[0] == '"' && s[nn - 1] == '"') {
            for (size_t i = 1; i < nn - 1; i++) {
                if (s[i] == '"') { lynbuf_free(&name); return false; } /* the quotes end before the name does */
                if (s[i] == '\\' && i + 1 < nn - 1) i++;
                lynbuf_putc(&name, s[i]);
            }
        } else {
            if (memchr(s, '<', nn) || memchr(s, '>', nn) || memchr(s, '"', nn) || (memchr(s, ',', nn) && memchr(s, '@', nn))) return false;
            lynbuf_append(&name, s, nn);
        }
        *shown = joined(name.data ? name.data : "", name.len, s + open + 1, n - open - 2);
        *bare = lyn_strndup(s + open + 1, n - open - 2);
        lynbuf_free(&name);
        return true;
    }
    if (!address_ok(s, n)) return false;
    *shown = lyn_strndup(s, n);
    *bare = lyn_strndup(s, n);
    return true;
}

const char *mail_address(const char *name, const char *email) {
    if (!email || !address_ok(email, strlen(email))) return "";
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    for (const char *p = name ? name : ""; *p; p++) lynbuf_putc(&b, (unsigned char)*p < ' ' || *p == 0x7f ? ' ' : *p);
    char *n = lyn_trim_alloc(b.data);
    lynbuf_free(&b);
    char *out = joined(n, strlen(n), email, strlen(email));
    free(n);
    /* encoded over more than one line it can't be given on as one */
    LynBuf one;
    lynbuf_init(&one);
    for (const char *p = out; *p; p++) if (*p != '\r' && *p != '\n') lynbuf_putc(&one, *p);
    free(out);
    return lyn_pstr(lynbuf_steal(&one));
}

LynVal *mail_file(const char *name, const char *type, const void *data, size_t len) {
    LynVal *f = lyn_p(lyn_obj());
    lyn_obj_set_str(f, "name", name ? name : "file");
    lyn_obj_set_str(f, "type", type ? type : "application/octet-stream");
    lyn_obj_set(f, "data", lyn_strn((const char *)data, len));
    return f;
}

/* ---------------- The message ---------------- */

/* One text with CR LF at its lines' ends: as it is when its lines are short, else in base64 */
static void part(LynBuf *b, const char *type, const char *text) {
    size_t line = 0, longest = 0;
    for (const char *p = text; *p; p++) { line = *p == '\n' ? 0 : line + 1; if (line > longest) longest = line; }
    lynbuf_appendf(b, "Content-Type: %s; charset=utf-8\r\nContent-Transfer-Encoding: %s\r\n\r\n", type, longest > 900 ? "base64" : "8bit");
    if (longest > 900) {
        char *e = lyn_b64_encode((const uint8_t *)text, strlen(text), false);
        for (size_t i = 0, n = strlen(e); i < n; i += 76) lynbuf_appendf(b, "%.76s\r\n", e + i);
        free(e);
        return;
    }
    for (const char *p = text; *p;) {
        if (*p == '\r' || *p == '\n') { p += *p == '\r' && p[1] == '\n' ? 2 : 1; lynbuf_puts(b, "\r\n"); } /* (a CR alone too: some servers take it for the end of a line) */
        else lynbuf_putc(b, *p++);
    }
    lynbuf_puts(b, "\r\n");
}

static bool type_ok(const char *s) {
    const char *slash = strchr(s, '/');
    for (const char *p = s; *p; p++) if (!isalnum((unsigned char)*p) && !strchr("!#$&-^_.+/", *p)) return false;
    return slash && slash != s && slash[1] && !strchr(slash + 1, '/');
}

static bool file_part(LynBuf *b, const LynVal *f, char *why, size_t cap) {
    const char *name = lyn_obj_get_str(f, "name", ""), *type = lyn_obj_get_str(f, "type", "");
    const LynVal *data = lyn_obj_get(f, "data");
    if (!data || data->type != LYN_STR) return no(why, cap, LYN_SAY_MAIL_FILE);
    if (!type_ok(type)) return no(why, cap, "\"%.60s\" isn't the type of a file", type);
    for (const char *p = name; *p; p++) if ((unsigned char)*p < ' ' || *p == 0x7f) return no(why, cap, "the name of a file has a line break or a control character in it");
    const char *base = strrchr(name, '/') ? strrchr(name, '/') + 1 : name;
    lynbuf_appendf(b, "Content-Type: %s\r\nContent-Disposition: attachment; filename=\"", type);
    for (const char *p = base; *p; p++) if (((unsigned char)*p & 0xc0) != 0x80) lynbuf_putc(b, *p == '"' || *p == '\\' || (unsigned char)*p > '~' ? '_' : *p);
    lynbuf_putc(b, '"');
    if (!plain(base)) { char *e = lyn_url_encode(base, strlen(base)); lynbuf_appendf(b, "; filename*=utf-8''%s", e); free(e); }
    lynbuf_puts(b, "\r\nContent-Transfer-Encoding: base64\r\n\r\n");
    char *e = lyn_b64_encode((const uint8_t *)data->u.s.ptr, data->u.s.len, false);
    for (size_t i = 0, n = strlen(e); i < n; i += 76) lynbuf_appendf(b, "%.76s\r\n", e + i);
    free(e);
    return true;
}

/* Those of one and of a list; as text for the head, in bare for the server */
static bool people(LynBuf *head, LynVal *bare, const char *one, const LynVal *list, const char *what, char *why, size_t cap) {
    size_t n = lyn_arr_len(list), start = head ? head->len : 0;
    for (size_t i = 0; i <= n; i++) {
        const char *s = i ? lyn_as_str(lyn_arr_get(list, i - 1), "") : one;
        char *shown, *b;
        if (!s) continue;
        if (!recipient(s, &shown, &b)) return no(why, cap, "\"%.100s\" isn't one address (%s)", s, what);
        if (head) lynbuf_appendf(head, "%s%s", head->len > start ? ",\r\n " : "", shown);
        bool there = false;
        for (size_t k = 0; k < lyn_arr_len(bare); k++) there = there || strcmp(lyn_as_str(lyn_arr_get(bare, k), ""), b) == 0;
        if (!there) lyn_arr_push(bare, lyn_str(b));
        free(shown); free(b);
    }
    return true;
}

char *lyn_mail_format(const LynMail *m, LynVal **to_all, char *why, size_t cap) {
    static const char *const OWN[] = {"from", "to", "cc", "bcc", "reply-to", "subject", "date", "message-id", "mime-version", "content-type", "content-transfer-encoding", "sender", "return-path", NULL};
    LynBuf b, to, cc, from, reply;
    lynbuf_init(&b); lynbuf_init(&to); lynbuf_init(&cc); lynbuf_init(&from); lynbuf_init(&reply);
    LynVal *all = lyn_arr(), *skip = lyn_arr();
    const char *subject = m->subject ? m->subject : "";
    bool ok = people(&from, skip, m->from ? m->from : "", NULL, "from", why, cap) && people(&to, all, m->to, m->to_all, "to", why, cap) && people(&cc, all, NULL, m->cc, "cc", why, cap) &&
              people(NULL, all, NULL, m->bcc, "bcc", why, cap) && people(&reply, skip, m->reply_to, NULL, "reply_to", why, cap);
    if (ok && !lyn_arr_len(all)) ok = no(why, cap, "it goes to nobody: " LYN_SAY_MAIL_TO " is empty");
    if (ok && lyn_arr_len(all) > 1000) ok = no(why, cap, "more than 1000 recipients");
    for (const char *p = subject; ok && *p; p++) if ((unsigned char)*p < ' ' || *p == 0x7f) ok = no(why, cap, "the subject has a line break or a control character in it");
    if (ok) {
        char date[64], *id = lyn_random_hex(12);
        time_t now = time(NULL);
        struct tm tm;
        gmtime_r(&now, &tm);
        lyn_mail_date(&tm, date, sizeof(date));
        lynbuf_appendf(&b, "From: %s\r\n", from.data);
        if (to.len) lynbuf_appendf(&b, "To: %s\r\n", to.data);
        if (cc.len) lynbuf_appendf(&b, "Cc: %s\r\n", cc.data);
        if (reply.len) lynbuf_appendf(&b, "Reply-To: %s\r\n", reply.data);
        lynbuf_puts(&b, "Subject: ");
        if (plain(subject)) lynbuf_puts(&b, subject); else encoded(&b, subject);
        const char *domain = strrchr(lyn_as_str(lyn_arr_get(skip, 0), ""), '@');
        lynbuf_appendf(&b, "\r\nDate: %s\r\nMessage-ID: <%s@%s>\r\nMIME-Version: 1.0\r\n", date, id, domain ? domain + 1 : "lyn");
        for (size_t i = 0; ok && m->headers && m->headers->type == LYN_OBJ && i < m->headers->u.o.len; i++) {
            const char *name = m->headers->u.o.entries[i].key;
            char *v = lyn_to_cstr_alloc(m->headers->u.o.entries[i].val);
            for (const char *p = name; *p; p++) if (!isalnum((unsigned char)*p) && *p != '-') ok = no(why, cap, "\"%.60s\" can't be the name of a header", name);
            for (int k = 0; OWN[k]; k++) if (lyn_strcasecmp(OWN[k], name) == 0) ok = no(why, cap, "the header %.60s is written by Lyn", name);
            for (const char *p = v; *p; p++) if ((unsigned char)*p < ' ' || (unsigned char)*p > '~') ok = no(why, cap, "the header %.60s may only have ASCII in one line", name);
            if (ok && *name) lynbuf_appendf(&b, "%s: %s\r\n", name, v);
            free(v);
        }
        size_t nf = lyn_arr_len(m->files);
        bool both = m->text && m->html;
        if (nf) lynbuf_appendf(&b, "Content-Type: multipart/mixed; boundary=\"mix%s\"\r\n\r\n--mix%s\r\n", id, id);
        if (both) {
            lynbuf_appendf(&b, "Content-Type: multipart/alternative; boundary=\"alt%s\"\r\n\r\n--alt%s\r\n", id, id);
            part(&b, "text/plain", m->text);
            lynbuf_appendf(&b, "--alt%s\r\n", id);
            part(&b, "text/html", m->html);
            lynbuf_appendf(&b, "--alt%s--\r\n", id);
        } else part(&b, m->html ? "text/html" : "text/plain", m->html ? m->html : m->text ? m->text : "");
        for (size_t i = 0; ok && i < nf; i++) {
            lynbuf_appendf(&b, "--mix%s\r\n", id);
            ok = file_part(&b, lyn_arr_get(m->files, i), why, cap);
        }
        if (nf) lynbuf_appendf(&b, "--mix%s--\r\n", id);
        free(id);
    }
    lynbuf_free(&to); lynbuf_free(&cc); lynbuf_free(&from); lynbuf_free(&reply);
    lyn_free(skip);
    if (ok) { *to_all = all; return lynbuf_steal(&b); }
    lyn_free(all);
    lynbuf_free(&b);
    return NULL;
}

/* ---------------- SMTP ---------------- */

/* Its answer, all lines; false: another one than want ("25" fits 250 and 251) */
static bool says(LynConn *k, const char *want, LynBuf *all, char *why, size_t cap) {
    char line[2048];
    if (all) lynbuf_clear(all);
    for (int n = 0; n < 200; n++) {
        if (!lyn_conn_line(k, line, sizeof(line))) return no(why, cap, "the mail server: %s", lyn_conn_error(k));
        if (all) lynbuf_puts(all, line);
        if (strlen(line) > 3 && line[3] == '-') continue;
        if (strncmp(line, want, strlen(want)) == 0) return true;
        line[strcspn(line, "\r\n")] = '\0';
        return no(why, cap, "the mail server says %.300s", line);
    }
    return no(why, cap, "the mail server talks without end");
}

static bool cmd(LynConn *k, const char *want, LynBuf *all, char *why, size_t cap, const char *fmt, ...) {
    LynBuf b;
    char part[1200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(part, sizeof(part), fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof(part)) return no(why, cap, "a line to the mail server is too long");
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%s\r\n", part);
    bool ok = lyn_conn_write(k, b.data, b.len) || no(why, cap, "the mail server: %s", lyn_conn_error(k));
    memset(b.data, 0, b.len);
    memset(part, 0, sizeof(part));
    lynbuf_free(&b);
    return ok && says(k, want, all, why, cap);
}

/* Is word one of those behind name in the answer to EHLO? word NULL: is name there */
static bool offers(const LynBuf *ehlo, const char *name, const char *word) {
    const char *line = ehlo->data ? strchr(ehlo->data, '\n') : NULL; /* the first line is its own name */
    while (line && *++line) {
        size_t n = strcspn(line, "\r\n"), l = strlen(name);
        const char *p = line + 4;
        if (n >= 4 + l && lyn_strncasecmp(p, name, l) == 0 && (n == 4 + l || strchr(" =", p[l]))) {
            if (!word) return true;
            for (p += l; p < line + n;) {
                while (p < line + n && strchr(" =", *p)) p++;
                size_t w = strcspn(p, " \r\n");
                if (w == strlen(word) && lyn_strncasecmp(p, word, w) == 0) return true;
                p += w ? w : 1;
            }
        }
        line = strchr(line, '\n');
    }
    return false;
}

static bool sign_in(LynConn *k, const LynBuf *ehlo, const char *user, const char *pass, char *why, size_t cap) {
    size_t un = strlen(user), pn = strlen(pass);
    if (un > 300 || pn > 300) return no(why, cap, "SMTP_USERNAME or SMTP_PASSWORD is too long");
    char two[700], *a, *b = NULL;
    bool ok;
    if (offers(ehlo, "AUTH", "PLAIN") || !offers(ehlo, "AUTH", "LOGIN")) {
        two[0] = '\0';
        memcpy(two + 1, user, un + 1);
        memcpy(two + un + 2, pass, pn);
        a = lyn_b64_encode((const uint8_t *)two, un + pn + 2, false);
        ok = cmd(k, "235", NULL, why, cap, "AUTH PLAIN %s", a);
    } else {
        a = lyn_b64_encode((const uint8_t *)user, un, false);
        b = lyn_b64_encode((const uint8_t *)pass, pn, false);
        ok = cmd(k, "334", NULL, why, cap, "AUTH LOGIN") && cmd(k, "334", NULL, why, cap, "%s", a) && cmd(k, "235", NULL, why, cap, "%s", b);
    }
    memset(two, 0, sizeof(two));
    free(a);
    free(b);
    return ok;
}

static bool by_smtp(LynApp *app, const char *raw, const char *from, const LynVal *to, char *why, size_t cap) {
    const LynEnv *e = &app->env;
    const char *host = app->mailer.smtp_host, *user = lyn_env_get(e, "SMTP_USERNAME", ""), *pass = lyn_env_get(e, "SMTP_PASSWORD", ""), *ca = lyn_env_get(e, "SMTP_CA_FILE", "");
    int port = app->mailer.smtp_port;
    const char *enc = lyn_env_get(e, "SMTP_ENCRYPTION", port == 465 ? "ssl" : port == 587 || *user ? "tls" : "none");
    bool ssl = strcmp(enc, "ssl") == 0, tls = strcmp(enc, "tls") == 0;
    if (!ssl && !tls && strcmp(enc, "none") != 0) return no(why, cap, "SMTP_ENCRYPTION is tls (STARTTLS), ssl (TLS from the start) or none, not \"%.40s\"", enc);
    LynConn *k = lyn_conn_open(host, port, 10000, false, why, cap);
    if (!k) return false;
    LynBuf ehlo;
    lynbuf_init(&ehlo);
    bool ok = true;
    if (!ssl && !tls && !lyn_conn_is_near(k)) ok = no(why, cap, "%.200s is on another network, where a mail without TLS can be read: set SMTP_ENCRYPTION=tls or ssl", host);
    ok = ok && (!ssl || lyn_conn_tls(k, host, ca, true, why, cap)) && says(k, "220", NULL, why, cap) && cmd(k, "250", &ehlo, why, cap, "EHLO localhost");
    if (ok && tls) {
        /* Somebody between could take the offer out of the answer: then nothing is sent, instead of sending it in the open */
        ok = (offers(&ehlo, "STARTTLS", NULL) || no(why, cap, "%.200s:%d offers no STARTTLS: set SMTP_ENCRYPTION=ssl (often port 465), or none for a server on this computer", host, port)) &&
             cmd(k, "220", NULL, why, cap, "STARTTLS") && lyn_conn_tls(k, host, ca, true, why, cap) && cmd(k, "250", &ehlo, why, cap, "EHLO localhost");
    }
    lyn_conn_limit(k, 60000);
    if (ok && *user) ok = sign_in(k, &ehlo, user, pass, why, cap);
    ok = ok && cmd(k, "25", NULL, why, cap, "MAIL FROM:<%s>", from);
    for (size_t i = 0; ok && i < lyn_arr_len(to); i++) ok = cmd(k, "25", NULL, why, cap, "RCPT TO:<%s>", lyn_as_str(lyn_arr_get(to, i), ""));
    ok = ok && cmd(k, "354", NULL, why, cap, "DATA");
    if (ok) {
        LynBuf b; /* a line that begins with a dot gets a second one */
        lynbuf_init(&b);
        for (const char *p = raw; *p; p++) { if (*p == '.' && (p == raw || p[-1] == '\n')) lynbuf_putc(&b, '.'); lynbuf_putc(&b, *p); }
        lynbuf_puts(&b, ".\r\n");
        ok = (lyn_conn_write(k, b.data, b.len) || no(why, cap, "the mail server: %s", lyn_conn_error(k))) && says(k, "250", NULL, why, cap);
        lynbuf_free(&b);
        if (ok) lyn_conn_write(k, "QUIT\r\n", 6); /* it has the mail: what it says now doesn't matter */
    }
    lynbuf_free(&ehlo);
    lyn_conn_close(k);
    return ok;
}

/* ---------------- The HTTP API of a provider ---------------- */

/* Its address and, for resend and postmark, in a list */
static LynVal *shown_list(const char *one, const LynVal *list, bool text) {
    LynVal *out = lyn_arr();
    LynBuf b;
    lynbuf_init(&b);
    for (size_t i = 0; i <= lyn_arr_len(list); i++) {
        char *shown = NULL, *bare = NULL;
        const char *s = i ? lyn_as_str(lyn_arr_get(list, i - 1), "") : one;
        if (!s || !recipient(s, &shown, &bare)) continue;
        lyn_arr_push(out, lyn_str(shown));
        lynbuf_appendf(&b, "%s%s", b.len ? ", " : "", shown);
        free(shown); free(bare);
    }
    if (text) { lyn_free(out); out = lyn_str(b.data ? b.data : ""); }
    lynbuf_free(&b);
    return out;
}

static void put_if(LynVal *o, const char *key, const char *v) { if (v) lyn_obj_set_str(o, key, v); }
static void put_list(LynVal *o, const char *key, const char *one, const LynVal *list, bool text) { if (one || lyn_arr_len(list)) lyn_obj_set(o, key, shown_list(one, list, text)); }

static bool by_api(LynApp *app, const char *name, const LynMail *m, char *why, size_t cap) {
    const LynEnv *e = &app->env;
    bool resend = strcmp(name, "resend") == 0, postmark = strcmp(name, "postmark") == 0;
    const char *key = lyn_env_get(e, "MAIL_API_KEY", ""), *domain = lyn_env_get(e, "MAIL_DOMAIN", ""), *at = lyn_env_get(e, "MAIL_API_URL", "");
    if (!*key) return no(why, cap, "MAIL_DRIVER=%s needs MAIL_API_KEY", name);
    if (!resend && !postmark && !*domain) return no(why, cap, "MAIL_DRIVER=mailgun needs MAIL_DOMAIN");
    LynVal *o = lyn_obj(), *headers = lyn_obj(), *files = lyn_arr();
    LynCall c = {.timeout = 15, .no_redirects = true, .headers = headers, .ca_file = lyn_env_get(e, "MAIL_CA_FILE", NULL)};
    LynBuf url, body;
    lynbuf_init(&url); lynbuf_init(&body);
    char *mark = NULL, *type = NULL;
    for (size_t i = 0; (resend || postmark) && i < lyn_arr_len(m->files); i++) {
        const LynVal *f = lyn_arr_get(m->files, i), *data = lyn_obj_get(f, "data");
        char *enc = data && data->type == LYN_STR ? lyn_b64_encode((const uint8_t *)data->u.s.ptr, data->u.s.len, false) : lyn_strdup("");
        LynVal *x = lyn_obj();
        lyn_obj_set_str(x, resend ? "filename" : "Name", lyn_obj_get_str(f, "name", ""));
        lyn_obj_set_str(x, resend ? "content_type" : "ContentType", lyn_obj_get_str(f, "type", ""));
        lyn_obj_set_str(x, resend ? "content" : "Content", enc);
        lyn_arr_push(files, x);
        free(enc);
    }
    if (resend || postmark) {
        put_list(o, resend ? "from" : "From", m->from, NULL, true);
        put_list(o, resend ? "to" : "To", m->to, m->to_all, postmark);
        put_list(o, resend ? "cc" : "Cc", NULL, m->cc, postmark);
        put_list(o, resend ? "bcc" : "Bcc", NULL, m->bcc, postmark);
        put_list(o, resend ? "reply_to" : "ReplyTo", m->reply_to, NULL, true);
        lyn_obj_set_str(o, resend ? "subject" : "Subject", m->subject ? m->subject : "");
        put_if(o, resend ? "text" : "TextBody", m->text);
        put_if(o, resend ? "html" : "HtmlBody", m->html);
        if (lyn_arr_len(files)) lyn_obj_set(o, resend ? "attachments" : "Attachments", lyn_clone(files));
        if (m->headers && resend) lyn_obj_set(o, "headers", lyn_clone(m->headers));
        else if (m->headers) {
            LynVal *list = lyn_arr();
            for (size_t i = 0; i < m->headers->u.o.len; i++) { LynVal *x = lyn_obj(); lyn_obj_set_str(x, "Name", m->headers->u.o.entries[i].key); lyn_obj_set(x, "Value", lyn_clone(m->headers->u.o.entries[i].val)); lyn_arr_push(list, x); }
            lyn_obj_set(o, "Headers", list);
        }
        lynbuf_puts(&url, *at ? at : resend ? "https://api.resend.com/emails" : "https://api.postmarkapp.com/email");
        c.json = o;
        if (resend) c.bearer = key; else lyn_obj_set_str(headers, "X-Postmark-Server-Token", key);
        lyn_obj_set_str(headers, "Accept", "application/json");
    } else {
        put_list(o, "from", m->from, NULL, true);
        put_list(o, "to", m->to, m->to_all, true);
        put_list(o, "cc", NULL, m->cc, true);
        put_list(o, "bcc", NULL, m->bcc, true);
        put_list(o, "h:Reply-To", m->reply_to, NULL, true);
        lyn_obj_set_str(o, "subject", m->subject ? m->subject : "");
        put_if(o, "text", m->text);
        put_if(o, "html", m->html);
        for (size_t i = 0; m->headers && i < m->headers->u.o.len; i++) { LynBuf n; lynbuf_init(&n); lynbuf_appendf(&n, "h:%s", m->headers->u.o.entries[i].key); lyn_obj_set(o, n.data, lyn_clone(m->headers->u.o.entries[i].val)); lynbuf_free(&n); }
        lynbuf_appendf(&url, "%s/%s/messages", *at ? at : "https://api.mailgun.net/v3", domain);
        c.user = "api";
        c.password = key;
        if (!lyn_arr_len(m->files)) c.form = o;
        else {
            mark = lyn_random_hex(16);
            for (size_t i = 0; i < o->u.o.len; i++) { char *v = lyn_to_cstr_alloc(o->u.o.entries[i].val); lynbuf_appendf(&body, "--%s\r\nContent-Disposition: form-data; name=\"%s\"\r\n\r\n%s\r\n", mark, o->u.o.entries[i].key, v); free(v); }
            for (size_t i = 0; i < lyn_arr_len(m->files); i++) {
                const LynVal *f = lyn_arr_get(m->files, i), *data = lyn_obj_get(f, "data");
                lynbuf_appendf(&body, "--%s\r\nContent-Disposition: form-data; name=\"attachment\"; filename=\"", mark);
                for (const char *p = lyn_obj_get_str(f, "name", ""); *p; p++) lynbuf_putc(&body, *p == '"' || *p == '\\' ? '_' : *p);
                lynbuf_appendf(&body, "\"\r\nContent-Type: %s\r\n\r\n", lyn_obj_get_str(f, "type", ""));
                if (data && data->type == LYN_STR) lynbuf_append(&body, data->u.s.ptr, data->u.s.len);
                lynbuf_puts(&body, "\r\n");
            }
            lynbuf_appendf(&body, "--%s--\r\n", mark);
            LynBuf t;
            lynbuf_init(&t);
            lynbuf_appendf(&t, "multipart/form-data; boundary=%s", mark);
            type = lynbuf_steal(&t);
            c.type = type; c.body = body.data; c.len = body.len;
        }
    }
    LynReply r;
    char err[500];
    bool ok = lyn_http_call(url.data, &c, &r, err, sizeof(err)) || no(why, cap, "%s: %s", name, err);
    if (ok && (r.status < 200 || r.status > 299)) ok = no(why, cap, "%s refused it (%d): %.200s", name, r.status, r.body);
    lyn_http_reply_free(&r);
    lyn_free(o); lyn_free(headers); lyn_free(files);
    lynbuf_free(&url); lynbuf_free(&body);
    free(mark); free(type);
    return ok;
}

/* ---------------- Sending ---------------- */

static void remember(LynMailer *mailer, const LynMail *m) {
    LynVal *r = lyn_obj(), *files = lyn_arr();
    lyn_obj_set_str(r, "from", m->from);
    LynVal *to = shown_list(m->to, m->to_all, true);
    lyn_obj_set(r, "to", to);
    lyn_obj_set(r, "cc", m->cc ? lyn_clone(m->cc) : lyn_arr());
    lyn_obj_set(r, "bcc", m->bcc ? lyn_clone(m->bcc) : lyn_arr());
    lyn_obj_set_str(r, "reply_to", m->reply_to ? m->reply_to : "");
    lyn_obj_set_str(r, "subject", m->subject ? m->subject : "");
    lyn_obj_set_str(r, "body", m->text ? m->text : m->html ? m->html : "");
    lyn_obj_set_bool(r, "html", m->html != NULL);
    lyn_obj_set_str(r, "html_body", m->html ? m->html : "");
    for (size_t i = 0; i < lyn_arr_len(m->files); i++) {
        const LynVal *f = lyn_arr_get(m->files, i), *data = lyn_obj_get(f, "data");
        LynVal *x = lyn_obj();
        lyn_obj_set_str(x, "name", lyn_obj_get_str(f, "name", ""));
        lyn_obj_set_str(x, "type", lyn_obj_get_str(f, "type", ""));
        lyn_obj_set_int(x, "size", data && data->type == LYN_STR ? (int64_t)data->u.s.len : 0);
        lyn_arr_push(files, x);
    }
    lyn_obj_set(r, "files", files);
    pthread_mutex_lock(&mailer->mu);
    lyn_arr_push(mailer->sent, r);
    pthread_mutex_unlock(&mailer->mu);
}

static bool into_file(LynMailer *mailer, const char *raw, char *why, size_t cap) {
    char *dir = lyn_strdup(mailer->log_path), *sl = strrchr(dir, '/');
    if (sl && sl > dir) { *sl = '\0'; lyn_mkdir_p(dir); }
    free(dir);
    pthread_mutex_lock(&mailer->mu);
    /* private from the first byte: mails hold links that sign somebody in */
    int fd = open(mailer->log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    FILE *f = fd >= 0 ? fdopen(fd, "ab") : NULL;
    bool ok = f != NULL;
    if (f) { fchmod(fd, 0600); ok = fprintf(f, "--- MAIL ---\n%s\n", raw) > 0; ok = fclose(f) == 0 && ok; }
    else if (fd >= 0) close(fd);
    pthread_mutex_unlock(&mailer->mu);
    return ok || no(why, cap, "%.300s can't be written", mailer->log_path);
}

static bool deliver(LynApp *app, LynMail m, char *why, size_t cap) {
    LynMailer *mailer = &app->mailer;
    const char *way = mailer->driver == LYN_MAIL_API ? lyn_env_get(&app->env, "MAIL_DRIVER", "") : mailer->driver == LYN_MAIL_SMTP ? "smtp" : mailer->driver == LYN_MAIL_LOG ? "log" : "none";
    if (!m.from) m.from = lyn_env_get(&app->env, "MAIL_FROM", "app@localhost");
    LynVal *to = NULL;
    char *raw = lyn_mail_format(&m, &to, why, cap), *shown = NULL, *from = NULL;
    if (!raw) return false;
    bool ok;
    recipient(m.from, &shown, &from);
    if (mailer->driver == LYN_MAIL_FAKE) { remember(mailer, &m); ok = true; }
    else if (mailer->driver == LYN_MAIL_LOG) ok = into_file(mailer, raw, why, cap);
    else if (mailer->driver == LYN_MAIL_SMTP) ok = by_smtp(app, raw, from, to, why, cap);
    else if (mailer->driver == LYN_MAIL_API) ok = by_api(app, way, &m, why, cap);
    else ok = no(why, cap, "nothing sends it: set MAIL_DRIVER to smtp, resend, postmark, mailgun or log");
    if (mailer->note && mailer->driver != LYN_MAIL_FAKE) {
        LynVal *all = shown_list(m.to, m.to_all, true);
        LynMailNote n = {.from = m.from, .to = lyn_as_str(all, ""), .subject = m.subject ? m.subject : "", .body = m.html ? m.html : m.text ? m.text : "", .is_html = m.html != NULL, .raw = raw,
                         .transport = way, .status = !ok ? "failed" : mailer->driver == LYN_MAIL_LOG ? "logged" : "sent", .cc = m.cc, .bcc = m.bcc, .reply_to = m.reply_to, .recipients = (int)lyn_arr_len(to)};
        mailer->note(mailer->note_ctx, &n);
        lyn_free(all);
    }
    lyn_free(to);
    free(raw); free(shown); free(from);
    return ok;
}

static LynApp *app_of(void) { LynReqCtx *rc = lyn_cur_rc(); return rc ? rc->app : NULL; }

bool mail_message(LynMail m) {
    LynApp *app = app_of();
    char why[700] = "there is no app here";
    if (app && deliver(app, m, why, sizeof(why))) return true;
    char *safe = app ? lyn_mask_secrets(&app->env, why) : lyn_strdup(why);
    fprintf(stderr, "[lyn] mail: %s\n", safe);
    free(safe);
    return false;
}

/* Files go into the queue as base64: what they hold may be no text */
int64_t mail_later(LynMail m) {
    LynApp *app = app_of();
    if (!app) return -1;
    char why[700];
    if (!m.from) m.from = lyn_env_get(&app->env, "MAIL_FROM", "app@localhost");
    LynVal *to = NULL;
    char *raw = lyn_mail_format(&m, &to, why, sizeof(why)); /* what is wrong with it shows now, not in the queue */
    free(raw);
    lyn_free(to);
    if (!raw) { fprintf(stderr, "[lyn] mail: %s\n", why); return -1; }
    LynVal *o = lyn_obj(), *files = lyn_arr();
    put_if(o, "to", m.to); put_if(o, "subject", m.subject); put_if(o, "text", m.text); put_if(o, "html", m.html); put_if(o, "from", m.from); put_if(o, "reply_to", m.reply_to);
    if (m.to_all) lyn_obj_set(o, "to_all", lyn_clone(m.to_all));
    if (m.cc) lyn_obj_set(o, "cc", lyn_clone(m.cc));
    if (m.bcc) lyn_obj_set(o, "bcc", lyn_clone(m.bcc));
    if (m.headers) lyn_obj_set(o, "headers", lyn_clone(m.headers));
    for (size_t i = 0; i < lyn_arr_len(m.files); i++) {
        const LynVal *f = lyn_arr_get(m.files, i), *data = lyn_obj_get(f, "data");
        LynVal *x = lyn_obj();
        char *enc = lyn_b64_encode((const uint8_t *)data->u.s.ptr, data->u.s.len, false);
        lyn_obj_set_str(x, "name", lyn_obj_get_str(f, "name", ""));
        lyn_obj_set_str(x, "type", lyn_obj_get_str(f, "type", ""));
        lyn_obj_set_str(x, "base64", enc);
        lyn_arr_push(files, x);
        free(enc);
    }
    lyn_obj_set(o, "files", files);
    LynJob job = {.type = LYN_MAIL_JOB, .data = o};
    int64_t id = lyn_queue_add(&app->queue, &job);
    lyn_free(o);
    return id;
}

LynVal *lyn_mail_job(LynReqCtx *rc, const LynVal *p, int64_t job_id, const char *lease) {
    (void)job_id; (void)lease;
    LynVal *files = lyn_arr();
    const LynVal *f = lyn_obj_get(p, "files");
    for (size_t i = 0; i < lyn_arr_len(f); i++) {
        const LynVal *x = lyn_arr_get(f, i);
        size_t n = 0;
        uint8_t *data = lyn_b64_decode(lyn_obj_get_str(x, "base64", ""), &n);
        LynVal *y = lyn_obj();
        lyn_obj_set_str(y, "name", lyn_obj_get_str(x, "name", ""));
        lyn_obj_set_str(y, "type", lyn_obj_get_str(x, "type", ""));
        lyn_obj_set(y, "data", lyn_strn(data ? (const char *)data : "", data ? n : 0));
        lyn_arr_push(files, y);
        free(data);
    }
    LynMail m = {.to = lyn_obj_get_str(p, "to", NULL), .subject = lyn_obj_get_str(p, "subject", NULL), .text = lyn_obj_get_str(p, "text", NULL), .html = lyn_obj_get_str(p, "html", NULL), .from = lyn_obj_get_str(p, "from", NULL),
                 .reply_to = lyn_obj_get_str(p, "reply_to", NULL), .to_all = lyn_obj_get(p, "to_all"), .cc = lyn_obj_get(p, "cc"), .bcc = lyn_obj_get(p, "bcc"), .files = files, .headers = lyn_obj_get(p, "headers")};
    char why[700] = "";
    bool ok = deliver(rc->app, m, why, sizeof(why));
    lyn_free(files);
    if (ok) return lyn_str("Sent");
    char *safe = lyn_mask_secrets(&rc->app->env, why);
    lyn_throw(500, lyn_pstr(safe));
    return NULL;
}
