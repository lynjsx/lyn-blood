/* The page_...() of lyn_test.h: a page of the app in Node, on the small DOM of runtime/testing/. Node gets one step a line and
 * answers with one; in between it asks for what the page needs, and this process answers with the app itself. Shared with Lyn
 * C++, COBOL, Roc and Blood: how a step is called there is LYN_PAGE_CALL in their lyn_lang.h. */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_test.h"

#include "lyn_crypto.h"
#include "lyn_http.h"
#include "lyn_names.h"
#include "lyn_runtime_files.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* How a step is called in a test: page_click_text("Save") */
#ifndef LYN_PAGE_CALL
#define LYN_PAGE_CALL "page_%s"
#endif
#ifndef LYN_PAGE_NAME
#define LYN_PAGE_NAME(op) (op) /* where a step has another name than in run.js */
#endif
#ifndef LYN_PAGE_NOTHING
#define LYN_PAGE_NOTHING "()"  /* after the name of a call that takes nothing */
#endif
#ifndef LYN_PAGE_VALUES
#define LYN_PAGE_VALUES "(", ", ", ")" /* before, between and after the values of the others */
#endif

enum { MAX_LINE = 64 << 20, SHOWN = 80, WINDOWS = 8 };

typedef struct {
    pid_t  pid;
    int    to, from;
    LynBuf said;      /* read, not yet used */
    size_t used;
} Window;

static Window g_windows[WINDOWS], *N = g_windows; /* a program each, begun by its first step */
static double g_seconds = 3;

/* Runs in Node before anything else: reads the scripts from the first line, so there is no file to write, and a message from each line after it */
static const char BOOT[] =
    "if (Number(process.versions.node.split('.')[0]) < 18) { console.log(JSON.stringify({ old: process.version })); process.exit(0); }\n"
    "const files = {}, made = {};\n"
    "const load = (name) => {\n"
    "  name = name.replace('./', '');\n"
    "  if (!(name in files)) return require(name);\n"
    "  if (!made[name]) { const m = { exports: {} }; made[name] = m; new Function('module', 'exports', 'require', files[name] + '\\n//# sourceURL=lyn-testing/' + name)(m, m.exports, load); }\n"
    "  return made[name].exports;\n"
    "};\n"
    "let step;\n"
    "const lines = require('readline').createInterface({ input: process.stdin, crlfDelay: Infinity });\n"
    "lines.on('line', (line) => { if (step) step(JSON.parse(line)); else { Object.assign(files, JSON.parse(line)); step = load('./run.js'); } });\n"
    "lines.on('close', () => process.exit(0));\n";

extern char **environ;

/* What Node sees of the environment: nothing of the app's settings, which a page has no business with */
static char **for_node(void) {
    static const char *const KEPT[] = {"PATH=", "HOME=", "TMPDIR=", "LANG=", "LC_ALL="};
    static char *env[8];
    size_t n = 0;
    for (char **e = environ; e && *e; e++)
        for (size_t i = 0; i < sizeof(KEPT) / sizeof(*KEPT); i++) if (n < 7 && strncmp(*e, KEPT[i], strlen(KEPT[i])) == 0) env[n++] = *e;
    env[n] = NULL;
    return env;
}

static bool start(void) {
    int in[2], out[2], bad[2], why = 0;
    if (pipe(in) != 0 || pipe(out) != 0 || pipe(bad) != 0) return false;
    for (int i = 0; i < 2; i++) { fcntl(in[i], F_SETFD, FD_CLOEXEC); fcntl(out[i], F_SETFD, FD_CLOEXEC); fcntl(bad[i], F_SETFD, FD_CLOEXEC); }
    signal(SIGPIPE, SIG_IGN);
    fflush(NULL);
    char **env = for_node();
    N->pid = fork();
    if (N->pid == 0) {
        char *const argv[] = {"node", "-e", (char *)(uintptr_t)BOOT, NULL};
        dup2(in[0], 0);
        dup2(out[1], 1);
        environ = env;
        execvp("node", argv);
        why = errno;
        if (write(bad[1], &why, sizeof(why)) < 0) _exit(126);
        _exit(127);
    }
    close(in[0]); close(out[1]); close(bad[1]);
    N->to = in[1];
    N->from = out[0];
    fcntl(N->to, F_SETFL, O_NONBLOCK);
    bool runs = N->pid > 0 && read(bad[0], &why, sizeof(why)) == 0; /* closed by exec: node is there */
    close(bad[0]);
    lynbuf_init(&N->said);
    return runs;
}

static bool hear(void) {
    char part[65536];
    ssize_t n;
    while ((n = read(N->from, part, sizeof(part))) < 0 && errno == EINTR) {}
    if (n <= 0 || N->said.len > MAX_LINE) return false;
    lynbuf_append(&N->said, part, (size_t)n);
    return true;
}

/* Sends a line, and reads meanwhile: Node could be writing, too, and wait until somebody reads that */
static bool tell(const LynVal *msg) {
    LynBuf b;
    lynbuf_init(&b);
    lyn_json_write(msg, &b, false);
    lynbuf_putc(&b, '\n');
    size_t at = 0;
    while (at < b.len) {
        struct pollfd p[2] = {{N->to, POLLOUT, 0}, {N->from, POLLIN, 0}};
        if (poll(p, 2, -1) < 0) { if (errno == EINTR) continue; break; }
        if (p[1].revents && !hear()) break;
        if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL)) break;
        if (!(p[0].revents & POLLOUT)) continue;
        ssize_t n = write(N->to, b.data + at, b.len - at);
        if (n > 0) at += (size_t)n;
        else if (n < 0 && errno != EAGAIN && errno != EINTR) break;
    }
    bool all = at == b.len;
    lynbuf_free(&b);
    return all;
}

/* The next line, to be freed; NULL when Node ended */
static LynVal *next_line(void) {
    for (;;) {
        char *from = N->said.data ? N->said.data + N->used : NULL, *end = from ? memchr(from, '\n', N->said.len - N->used) : NULL;
        if (end) {
            LynVal *v = lyn_json_parse_ex(from, (size_t)(end - from), MAX_LINE, LYN_JSON_MAX_DEPTH, NULL, 0);
            N->used = (size_t)(end + 1 - N->said.data);
            if (N->used == N->said.len) { lynbuf_clear(&N->said); N->used = 0; }
            return v ? v : (lyn_obj)();
        }
        if (N->used) { /* what was read is given back */
            memmove(N->said.data, N->said.data + N->used, N->said.len - N->used);
            N->said.len -= N->used;
            N->said.data[N->said.len] = '\0';
            N->used = 0;
        }
        if (!hear()) return NULL;
    }
}

static LynVal *cookies(void) {
    LynVal *jar = lyn_test_cookies(NULL), *all = (lyn_arr)();
    for (size_t i = 0; i < jar->u.o.len; i++) {
        LynVal *c = (lyn_arr)();
        lyn_arr_push(c, (lyn_str)(jar->u.o.entries[i].key));
        lyn_arr_push(c, (lyn_str)(lyn_as_str(jar->u.o.entries[i].val, "")));
        lyn_arr_push(c, (lyn_bool)(lyn_test_cookie_shown(jar->u.o.entries[i].key)));
        lyn_arr_push(all, c);
    }
    (lyn_free)(lyn_test_cookies(jar));
    return all;
}

static void header(LynVal *all, const char *name, const char *value) {
    LynVal *h = (lyn_arr)();
    lyn_arr_push(h, (lyn_str)(name));
    lyn_arr_push(h, (lyn_str)(value));
    lyn_arr_push(all, h);
}

/* What the page asks for: the app answers it */
static bool answer(const LynVal *r) {
    const LynVal *sent = lyn_obj_get(r, "headers");
    LynVal *headers = (lyn_obj)(), *back = (lyn_arr)(), *res = (lyn_obj)(), *msg = (lyn_obj)();
    for (size_t i = 0; i < lyn_arr_len(sent); i++) {
        const LynVal *h = lyn_arr_get(sent, i);
        lyn_obj_set_str(headers, lyn_as_str(lyn_arr_get(h, 0), ""), lyn_as_str(lyn_arr_get(h, 1), ""));
    }
    size_t len = 0;
    uint8_t *body = lyn_b64_decode(lyn_obj_get_str(r, "body", ""), &len);
    LynHttpResponse out;
    lyn_test_ask(lyn_obj_get_str(r, "method", "GET"), lyn_obj_get_str(r, "target", "/"), headers, body, len, &out);
    free(body);
    if (out.ctype) header(back, "Content-Type", out.ctype);
    for (size_t i = 0; out.headers && i < out.headers->u.o.len; i++)
        if (lyn_strcasecmp(out.headers->u.o.entries[i].key, "Content-Type") != 0) header(back, out.headers->u.o.entries[i].key, lyn_as_str(out.headers->u.o.entries[i].val, ""));
    char *b64 = lyn_b64_encode((const uint8_t *)(out.body ? out.body : ""), out.body ? out.body_len : 0, false);
    lyn_obj_set_int(res, "id", lyn_obj_get_int(r, "id", 0));
    lyn_obj_set_int(res, "status", out.status);
    lyn_obj_set(res, "headers", back);
    lyn_obj_set_str(res, "body", b64);
    lyn_obj_set(msg, "response", res);
    lyn_obj_set(msg, "cookies", cookies());
    free(b64);
    lyn_http_resp_free(&out);
    bool ok = tell(msg);
    (lyn_free)(msg);
    return ok;
}

/* What scripts of the page made of the cookies */
static void take_cookies(const LynVal *said) {
    const LynVal *wrote = lyn_obj_get(said, "wrote");
    for (size_t i = 0; i < lyn_arr_len(wrote); i++) {
        const LynVal *c = lyn_arr_get(wrote, i);
        lyn_test_set_cookie(lyn_as_str(lyn_arr_get(c, 0), ""), lyn_as_str(lyn_arr_get(c, 1), NULL));
    }
}

/* page_type("#name", "Mate"), as it stands in the test */
static void put_call(LynBuf *b, const char *op, const LynVal *with) {
    static const char *const PUT[] = {LYN_PAGE_VALUES};
    lynbuf_appendf(b, LYN_PAGE_CALL "%s", LYN_PAGE_NAME(op), with->u.o.len ? PUT[0] : LYN_PAGE_NOTHING);
    for (size_t i = 0; i < with->u.o.len; i++) {
        const LynVal *v = with->u.o.entries[i].val;
        if (strcmp(with->u.o.entries[i].key, "data") == 0) continue; /* (a file) */
        if (i) lynbuf_puts(b, PUT[1]);
        if (v->type != LYN_STR) { char *t = lyn_json_stringify(v); lynbuf_puts(b, t); free(t); continue; }
        const char *s = lyn_as_str(v, "");
        size_t n = strlen(s), most = lyn_utf8_bytes(s, n, SHOWN);
        lynbuf_putc(b, '"');
        lynbuf_append(b, s, most);
        lynbuf_puts(b, most < n ? "...\"" : "\"");
    }
    if (with->u.o.len) lynbuf_puts(b, PUT[2]);
}

static _Noreturn void failed(const char *op, const LynVal *with, const LynVal *said, const char *why, const char *file, int line) {
    LynBuf b;
    lynbuf_init(&b);
    put_call(&b, op, with);
    lynbuf_appendf(&b, ": %s", why);
    const LynVal *errors = lyn_obj_get(said, "errors");
    if (lyn_obj_has(said, "address")) lynbuf_appendf(&b, "\nThe page %s shows: %s", lyn_obj_get_str(said, "address", ""), lyn_obj_get_str(said, "shows", ""));
    for (size_t i = 0; strcmp(op, "no_errors") != 0 && i < lyn_arr_len(errors); i++) lynbuf_appendf(&b, "\nAn error in the page: %s", lyn_as_str(lyn_arr_get(errors, i), ""));
    for (int i = 0; i < WINDOWS; i++) if (g_windows[i].pid > 0) kill(g_windows[i].pid, SIGKILL);
    lyn_test_fail(b.data, file, line);
    _exit(3);
}

const char *lyn_page_step(const char *op, LynVal *with, const char *file, int line) {
    if (!N->pid) {
        if (!start()) failed(op, with, NULL, "a test that opens a page needs Node, version 18 or newer, and there is no program node on the PATH: https://nodejs.org (the app itself doesn't need it)", file, line);
        static const char *const FILES[] = {"fake-dom.js", "fake-browser.js", "run.js"};
        LynVal *files = (lyn_obj)();
        for (size_t i = 0; i < sizeof(FILES) / sizeof(*FILES); i++) {
            const LynRuntimeFile *f = lyn_runtime_file(lyn_fmt("testing/%s", FILES[i]));
            if (f) lyn_obj_set(files, FILES[i], (lyn_strn)((const char *)f->data, f->len));
        }
        tell(files); /* (an old Node doesn't read it, and says why) */
        (lyn_free)(files);
    }
    LynVal *msg = (lyn_clone)(with), *said;
    lyn_obj_set_str(msg, "op", op);
    lyn_obj_set_double(msg, "limit", g_seconds * 1000);
    lyn_obj_set(msg, "cookies", cookies());
    tell(msg);
    (lyn_free)(msg);
    while ((said = next_line()) != NULL) {
        take_cookies(said);
        const LynVal *r = lyn_obj_get(said, "request");
        if (!r) break;
        answer(r); /* (when Node ended, the next line says so) */
        (lyn_free)(said);
    }
    if (!said) failed(op, with, NULL, "Node ended before the page did", file, line);
    if (lyn_obj_has(said, "old")) failed(op, with, NULL, lyn_fmt("a test that opens a page needs Node 18 or newer; the program node on the PATH is %s", lyn_obj_get_str(said, "old", "")), file, line);
    if (lyn_obj_has(said, "failed")) failed(op, with, said, lyn_obj_get_str(said, "failed", ""), file, line);
    lyn_p(said);
    (lyn_free)(with);
    return lyn_obj_get_str(said, "done", NULL);
}

void page_seconds(double most) { g_seconds = most > 0 ? most : 0; }

void page_window(int number) {
    if (number < 1 || number > WINDOWS) lyn_test_fail(lyn_fmt(LYN_SAY_WINDOW ": 1 to %d, not %d", WINDOWS, number), NULL, 0);
    N = &g_windows[number - 1];
}

/* ---------------- The steps ---------------- */

static LynVal *texts(const char *k1, const char *v1, const char *k2, const char *v2) {
    LynVal *o = (lyn_obj)();
    if (k1) lyn_obj_set_str(o, k1, v1 ? v1 : "");
    if (k2) lyn_obj_set_str(o, k2, v2 ? v2 : "");
    return o;
}

#define STEP1(name, key)        void lyn_page_##name(const char *key, const char *file, int line) { lyn_page_step(#name, texts(#key, key, NULL, NULL), file, line); }
#define STEP2(name, key, other) void lyn_page_##name(const char *key, const char *other, const char *file, int line) { lyn_page_step(#name, texts(#key, key, #other, other), file, line); }
#define GIVES(name)             const char *lyn_page_##name(const char *file, int line) { return lyn_page_step(#name, (lyn_obj)(), file, line); }

STEP1(open, address)
STEP1(click, selector)
STEP1(click_text, text)
STEP2(type, selector, text)
STEP2(choose, selector, option)
STEP2(press, selector, key)
STEP1(submit, selector)
STEP2(drag, from, to)
STEP1(see, text)
STEP1(not_see, text)
STEP2(see_in, selector, text)
STEP1(there, selector)
STEP1(not_there, selector)
STEP2(value, selector, value)
STEP1(title, text)
STEP1(at, address)
GIVES(text)
GIVES(html)
GIVES(address)

void lyn_page_back(const char *file, int line) { lyn_page_step("back", (lyn_obj)(), file, line); }
void lyn_page_no_errors(const char *file, int line) { lyn_page_step("no_errors", (lyn_obj)(), file, line); }

void lyn_page_wait(int ms, const char *file, int line) {
    LynVal *o = (lyn_obj)();
    lyn_obj_set_int(o, "ms", ms);
    lyn_page_step("wait", o, file, line);
}

void lyn_page_status(int want, const char *file, int line) {
    LynVal *o = (lyn_obj)();
    lyn_obj_set_int(o, "status", want);
    lyn_page_step("status", o, file, line);
}

void lyn_page_answer(const char *address, int status, const char *type, const char *body, const char *file, int line) {
    LynVal *o = texts("prefix", address, NULL, NULL);
    lyn_obj_set_int(o, "status", status);
    lyn_obj_set_str(o, "type", type ? type : "text/plain");
    lyn_obj_set_str(o, "body", body ? body : "");
    lyn_page_step("answer", o, file, line);
}

void lyn_page_attach(const char *selector, const char *filename, const char *type, const void *data, size_t len, const char *file, int line) {
    LynVal *o = texts("selector", selector, "filename", filename);
    char *b64 = lyn_b64_encode((const uint8_t *)data, len, false);
    lyn_obj_set_str(o, "type", type ? type : "application/octet-stream");
    lyn_obj_set_str(o, "data", b64);
    free(b64);
    lyn_page_step("attach", o, file, line);
}
