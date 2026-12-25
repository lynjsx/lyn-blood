/* `lync test` (LYN_TOOL): the source files of tests/ are compiled into the app, and each TEST runs in a process of its own */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_test.h"

#include "lyn_activity.h"
#include "lyn_http.h"
#include "lyn_names.h"
#include "lyn_devtools.h"
#include "lyn_blood.h"
#include "lyn_project.h"
#include "lyn_serve.h"
#include "lyn_worker.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { TEST_SECONDS = 60, FAILED = 3 };

typedef struct { const char *name, *file; void (*fn)(void); } Case;
static struct { Case *c; size_t n; } g_all;
static struct {
    LynApp         *app;
    LynVal         *cookies, *next;   /* {name: value}, headers of the next request */
    LynVal         *shown;            /* {name: true}: cookies that a script may read */
    LynHttpResponse last;
    bool            asked;
    LynReqCtx       rc;
    int             out;              /* why it failed goes there */
} T;

void (*lyn_test_run_case)(size_t number);
bool (*lyn_test_find)(LynApp *app, const char *folder);

void lyn_test_add(const char *name, void (*fn)(void), const char *file) {
    g_all.c = (Case *)realloc(g_all.c, (g_all.n + 1) * sizeof(Case));
    g_all.c[g_all.n++] = (Case){name, file, fn};
}

/* ---------------- Failing ---------------- */

static _Noreturn void fail(const char *file, int line, const char *text) {
    char head[1200];
    const char *rel = file && T.app ? lyn_paths_rel(T.app->paths, file) : file;
    int n = file ? snprintf(head, sizeof(head), "%s:%d: ", rel, line) : 0;
    if (n > 0 && write(T.out, head, (size_t)n) < 0) _exit(FAILED);
    if (write(T.out, text, strlen(text)) < 0) _exit(FAILED);
    if (T.asked && T.last.body && T.last.body_len) {
        size_t most = lyn_utf8_bytes(T.last.body, T.last.body_len, 600);
        if (write(T.out, "\n", 1) < 0 || write(T.out, T.last.body, most) < 0) _exit(FAILED);
    }
    fflush(NULL);
    _exit(FAILED);
}

void lyn_test_fail(const char *text, const char *file, int line) { T.asked = false; fail(file, line, text); }

void lyn_test_check(bool so, const char *what, const char *file, int line) {
    if (!so) fail(file, line, lyn_fmt("%s isn't so", what));
}

void lyn_test_status(int want, const char *file, int line) {
    if (!T.asked) fail(file, line, LYN_SAY_TEST("status") ": nothing was asked yet");
    if (T.last.status != want) fail(file, line, lyn_fmt("the status is %d, not %d", T.last.status, want));
}

/* Of a page, what stands in <script>, <style> and <template> is seen by nobody: the state in a script may hold what the page
 * doesn't show. `bare`: also without the <!-- --> that the runtime puts between pieces of text */
static char *seen(const char *b, bool page, bool bare) {
    static const char *const HIDDEN[] = {"<script", "<style", "<template", NULL};
    LynBuf out;
    lynbuf_init(&out);
    lynbuf_puts(&out, "");
    while (*b) {
        const char *is = NULL;
        size_t n = 0;
        for (int i = 0; page && *b == '<' && HIDDEN[i] && !is; i++) if (n = strlen(HIDDEN[i]), lyn_strncasecmp(b, HIDDEN[i], n) == 0 && strchr(" >/\t\r\n", b[n])) is = HIDDEN[i] + 1;
        if (is) { /* to the end tag of the same name; templates may stand in each other */
            int deep = 0;
            do {
                bool ends = b[0] == '<' && b[1] == '/';
                if (*b == '<' && lyn_strncasecmp(b + 1 + ends, is, n - 1) == 0 && b[n + ends] && strchr(" >/\t\r\n", b[n + ends])) deep += ends ? -1 : *is == 't' || !deep;
                b++;
            } while (*b && deep > 0);
            while (*b && *b++ != '>') {}
            continue;
        }
        const char *e = bare && strncmp(b, "<!--", 4) == 0 ? strstr(b, "-->") : NULL;
        if (e) b = e + 3; else lynbuf_putc(&out, *b++);
    }
    return lynbuf_steal(&out);
}

/* Does somebody who gets this answer read the text? page: it is HTML */
bool lyn_test_shows(const char *b, bool page, const char *text) {
    bool has = false;
    char *safe = lyn_html_escape(text);
    for (int bare = 0; bare < 2 && !has; bare++) {
        char *is = seen(b, page, bare);
        has = strstr(is, text) || strstr(is, safe);
        free(is);
    }
    free(safe);
    return has;
}

void lyn_test_see(const char *text, bool there, const char *file, int line) {
    if (!T.asked) fail(file, line, LYN_SAY_TEST("see") ": nothing was asked yet");
    bool has = lyn_test_shows(T.last.body ? T.last.body : "", T.last.ctype && lyn_strncasecmp(T.last.ctype, "text/html", 9) == 0, text);
    if (has != there) fail(file, line, lyn_fmt("\"%s\" is %s the answer", text, there ? "not in" : "in"));
}

void lyn_test_redirect(const char *address, const char *file, int line) {
    if (!T.asked) fail(file, line, LYN_SAY_TEST("redirect") ": nothing was asked yet");
    const char *to = test_header("Location");
    LynBuf b; /* as written, or as it goes out: a header has ASCII alone, so other letters are %C4%8D there (lyn_page_redirect) */
    lynbuf_init(&b);
    for (const char *c = address; *c; c++) {
        if ((unsigned char)*c >= 0x80 || *c == ' ') lynbuf_appendf(&b, "%%%02X", (unsigned char)*c); else lynbuf_putc(&b, *c);
    }
    bool same = strcmp(to, address) == 0 || strcmp(to, b.data ? b.data : "") == 0;
    lynbuf_free(&b);
    if (T.last.status < 300 || T.last.status > 399 || !same) fail(file, line, lyn_fmt("it goes to \"%s\" (status %d), not to \"%s\"", to, T.last.status, address));
}

void lyn_test_int(int64_t got, int64_t want, const char *what, const char *file, int line) {
    if (got != want) { T.asked = false; fail(file, line, lyn_fmt("%s is %lld, not %lld", what, (long long)got, (long long)want)); }
}

void lyn_test_str(const char *got, const char *want, const char *what, const char *file, int line) {
    if (!got || strcmp(got, want) != 0) { T.asked = false; fail(file, line, lyn_fmt("%s is %s%s%s, not \"%s\"", what, got ? "\"" : "", got ? got : "NULL", got ? "\"" : "", want)); }
}

void lyn_test_same(const LynVal *got, const char *json, const char *what, const char *file, int line) {
    LynVal *want = lyn_json_parse(json, NULL, 0);
    if (!want) fail(file, line, lyn_fmt(LYN_SAY_TEST("same") ": %s isn't JSON", json));
    if (got ? lyn_equal(got, want) : want->type == LYN_NULL) return;
    T.asked = false;
    fail(file, line, lyn_fmt("%s is %s, not %s", what, got ? lyn_pstr(lyn_json_stringify(got)) : "NULL", json));
}

/* ---------------- Asking ---------------- */

static void keep_cookies(const LynVal *set) {
    for (size_t i = 0; i < lyn_arr_len(set); i++) {
        const char *c = lyn_as_str(lyn_arr_get(set, i), ""), *eq = strchr(c, '='), *end = c + strcspn(c, ";");
        if (!eq || eq > end) continue;
        char *name = lyn_strndup(c, (size_t)(eq - c)), *value = lyn_strndup(eq + 1, (size_t)(end - eq - 1));
        if (strstr(end, "HttpOnly")) lyn_obj_del(T.shown, name); else lyn_obj_set_bool(T.shown, name, true);
        if (!*value || strstr(end, "Max-Age=0")) lyn_obj_del(T.cookies, name);
        else lyn_obj_set_str(T.cookies, name, value);
        free(name); free(value);
    }
}

static LynVal *cookie_header(void) {
    LynBuf b;
    lynbuf_init(&b);
    for (size_t i = 0; i < T.cookies->u.o.len; i++) lynbuf_appendf(&b, "%s%s=%s", i ? "; " : "", T.cookies->u.o.entries[i].key, lyn_as_str(T.cookies->u.o.entries[i].val, ""));
    LynVal *v = (lyn_str)(b.data ? b.data : "");
    lynbuf_free(&b);
    return v;
}

int lyn_test_ask(const char *method, const char *address, LynVal *headers, const void *body, size_t len, LynHttpResponse *out) {
    if (!headers) headers = (lyn_obj)();
    if (!lyn_obj_has(headers, "Host")) lyn_obj_set_str(headers, "Host", "localhost");
    if (T.cookies->u.o.len) lyn_obj_set(headers, "Cookie", cookie_header());
    int status = 0;
    LynVal *req = lyn_http_request(T.app, method, address, headers, (const char *)body, len, "127.0.0.1", &status);
    if (!req) {
        lyn_http_resp_init(out);
        lyn_http_resp_set_body(out, status, "text/plain", "", 0);
    } else {
        lyn_http_handle(T.app, req, out);
        (lyn_free)(req);
    }
    lyn_set_cur_rc(&T.rc);
    keep_cookies(out->set_cookies);
    return out->status;
}

int test_send(const char *method, const char *address, const char *type, const void *body, size_t len) {
    LynVal *headers = T.next;
    T.next = (lyn_obj)();
    if (type) lyn_obj_set_str(headers, "Content-Type", type);
    if (T.asked) lyn_http_resp_free(&T.last);
    T.asked = true;
    return lyn_test_ask(method, address, headers, body, len, &T.last);
}

int test_get(const char *address) { return test_send("GET", address, NULL, NULL, 0); }

int test_post(const char *address, const LynVal *json) {
    char *text = json ? lyn_json_stringify(json) : NULL;
    int st = test_send("POST", address, text ? "application/json" : NULL, text, text ? strlen(text) : 0);
    free(text);
    return st;
}

int test_upload(const char *address, const char *field, const char *filename, const char *type, const void *data, size_t len) {
    static const char LINE[] = "lyn-test-6b1f0e5d2c";
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "--%s\r\nContent-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\nContent-Type: %s\r\n\r\n", LINE, field, filename, type ? type : "application/octet-stream");
    lynbuf_append(&b, (const char *)data, len);
    lynbuf_appendf(&b, "\r\n--%s--\r\n", LINE);
    int st = test_send("POST", address, lyn_fmt("multipart/form-data; boundary=%s", LINE), b.data, b.len);
    lynbuf_free(&b);
    return st;
}

void test_with(const char *header, const char *value) { lyn_obj_set_str(T.next, header, value); }

LynVal *test_rpc(const char *function, const LynVal *args) {
    LynVal *call = lyn_obj();
    lyn_obj_set_str(call, "fn", function);
    lyn_obj_set(call, "args", args ? lyn_clone(args) : lyn_arr());
    test_with("X-Lyn-Rpc", "1");
    test_post("/_lyn/rpc", call);
    LynVal *r = test_json();
    if (!lyn_obj_get_bool(r, "ok", false)) return NULL;
    LynVal *v = lyn_obj_get(r, "result");
    return v ? v : lyn_null();
}

void test_as(const LynVal *account) {
    lyn_free(T.cookies);
    T.cookies = (lyn_obj)();
    LynVal *req = (lyn_obj)();
    LynReqCtx rc;
    lyn_req_init(&rc, T.app, req);
    lyn_set_cur_rc(&rc);
    /* What the test doesn't say of the account, such as its name and its role, is what the table of the accounts says */
    LynVal *who = (lyn_clone)(account), *row = lyn_account_row(T.app, lyn_obj_get(account, "id"), NULL);
    for (size_t i = 0; row && row->type == LYN_OBJ && i < row->u.o.len; i++)
        if (!lyn_obj_has(who, row->u.o.entries[i].key)) lyn_obj_set(who, row->u.o.entries[i].key, (lyn_clone)(row->u.o.entries[i].val));
    bool in = lyn_req_login(&rc, who);
    (lyn_free)(who);
    (lyn_free)(row);
    char *line = in ? lyn_session_cookie_header(&rc.session) : NULL;
    LynVal *set = (lyn_arr)();
    if (line) lyn_arr_push(set, (lyn_str)(line));
    keep_cookies(set);
    (lyn_free)(set);
    free(line);
    lyn_req_free(&rc);
    (lyn_free)(req);
    lyn_set_cur_rc(&T.rc);
    T.asked = false;
    if (!in) fail(NULL, 0, LYN_SAY_TEST("as") ": this account isn't in the table of the accounts, or has no id");
}

void test_as_guest(void) { lyn_free(T.cookies); T.cookies = (lyn_obj)(); }

bool lyn_test_cookie_shown(const char *name) { return lyn_obj_has(T.shown, name); }

void lyn_test_set_cookie(const char *name, const char *value) {
    if (value) { lyn_obj_set_str(T.cookies, name, value); lyn_obj_set_bool(T.shown, name, true); }
    else lyn_obj_del(T.cookies, name);
}

LynVal *lyn_test_cookies(LynVal *instead) { LynVal *was = T.cookies; T.cookies = instead ? instead : (lyn_obj)(); return was; }

const struct LynHttpResponse *lyn_test_last(void) { return T.asked ? &T.last : NULL; }

const char *test_body(void) { return T.asked && T.last.body ? T.last.body : ""; }

const char *test_header(const char *name) {
    if (!T.asked) return "";
    if (lyn_strcasecmp(name, "Content-Type") == 0) return T.last.ctype ? T.last.ctype : "";
    const char *v = lyn_http_header(T.last.headers, name);
    return v ? v : "";
}

LynVal *test_json(void) { return T.asked && T.last.body ? lyn_p((lyn_json_parse)(T.last.body, NULL, 0)) : NULL; }

/* ---------------- What else happened ---------------- */

LynVal *test_mails(void) { return lyn_p(lyn_mailer_sent(&T.app->mailer)); }

LynVal *test_live(const char *channel) {
    int64_t latest = 0;
    LynVal *events = lyn_live_since(&T.app->live, channel, 0, &latest), *out = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(events); i++) {
        const LynVal *e = lyn_arr_get(events, i), *p = lyn_obj_get(e, "payload");
        lyn_arr_push(out, lyn_clone(p ? p : e));
    }
    (lyn_free)(events);
    return out;
}

int test_jobs(void) {
    int most = 1000;
    LynVal *was = lyn_db_query_one(T.app->db, "SELECT COUNT(*) AS n FROM lyn_jobs WHERE status = 'dead'", NULL);
    do lyn_db_exec(T.app->db, "UPDATE lyn_jobs SET available_at = 0 WHERE status = 'pending'", NULL); while (lyn_work_one_job(T.app) && --most > 0);
    lyn_set_cur_rc(&T.rc);
    LynVal *now = lyn_db_query_one(T.app->db, "SELECT COUNT(*) AS n FROM lyn_jobs WHERE status = 'dead'", NULL);
    return (int)(lyn_obj_get_int(now, "n", 0) - lyn_obj_get_int(was, "n", 0));
}

void test_task(const char *function) {
    LynVal *all = lyn_schedule_list(&T.app->schedule);
    size_t at = lyn_arr_len(all), n = strlen(function);
    char *name = NULL, err[512] = "";
    for (size_t i = 0; i < lyn_arr_len(all) && !name; i++) {
        const char *is = lyn_obj_get_str(lyn_arr_get(all, i), "name", "");
        size_t l = strlen(is);
        if (strcmp(is, function) == 0 || (l > n && is[l - n - 1] == '.' && strcmp(is + l - n, function) == 0)) { name = lyn_strdup(is); at = i; }
    }
    (lyn_free)(all);
    T.asked = false;
    if (!name) fail(NULL, 0, lyn_fmt(LYN_SAY_TEST("task") ": there is no " LYN_SAY_SCHEDULED " function %s", function));
    double ms = 0;
    bool ok = lyn_schedule_take(&T.app->schedule, at) && lyn_run_task(T.app, at, name, -1, &ms, err, sizeof(err));
    lyn_set_cur_rc(&T.rc);
    if (!ok) fail(NULL, 0, lyn_fmt("the task %s failed: %s", function, err));
    free(name);
}

/* ---------------- Running them ---------------- */

static _Noreturn void run_one(LynApp *app, const Case *c, int out) {
    alarm(TEST_SECONDS);
    LynVal *none = (lyn_obj)();
    T.app = app;
    T.out = out;
    T.cookies = (lyn_obj)();
    T.next = (lyn_obj)();
    T.shown = (lyn_obj)();
    lyn_req_init(&T.rc, app, none);
    lyn_set_cur_rc(&T.rc);
    if (c->fn) lyn_app_run_init(app, (LynInitFn)c->fn); else if (lyn_test_run_case) /* (a function without parameters ignores the one it gets) */ lyn_test_run_case((size_t)(c - g_all.c) + 1);
    if (T.rc.err_status) { T.asked = false; fail(T.rc.err_file, T.rc.err_line, lyn_fmt("the test itself ended: %s", T.rc.err_msg)); }
    fflush(NULL);
    _exit(0);
}

#ifndef LYN_TEST_EXAMPLE
#define LYN_TEST_EXAMPLE "    #include \"lyn_test.h\"\n\n    TEST(\"the start page\") {\n        test_get(\"/\");\n        test_status(200);\n    }\n"
#endif

static bool by_word(const Case *c, const char *file, const char *word) { return !word || !*word || strstr(c->name, word) || strstr(file, word); }

static LynApp *load(const char *dir) {
    static char tests[PATH_MAX];
    LynVal *errors = NULL;
    snprintf(tests, sizeof(tests), "%s/tests", dir);
    struct stat st;
    if (stat(tests, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "There is no folder tests/ here. Make one with a file such as tests/pages" LYN_EXT ":\n\n" LYN_TEST_EXAMPLE);
        return NULL;
    }
    setenv("LYN_ENV", "test", 0); /* .env may say production */
    setenv("APP_ENV", "test", 0); /* what an app itself asks for */
    lyn_app_testing = tests;
    LynApp *app = lyn_app_load(dir, &errors);
    if (!app) lyn_print_errors(errors);
    lyn_free(errors);
    if (app && lyn_test_find && !lyn_test_find(app, tests)) { lyn_app_free(app); return NULL; }
    return app;
}

int lyn_test_one(const char *dir, size_t index, int out) {
    fcntl(out, F_SETFD, FD_CLOEXEC);
    LynApp *app = load(dir);
    if (!app || index >= g_all.n) _exit(1);
    run_one(app, &g_all.c[index], out);
}

typedef struct { const Case *c; const char *file; pid_t pid; int fd; } Run;

/* (a program of its own: after a mere fork, macOS' own libraries can crash) */
static bool start(LynApp *app, size_t index, Run *r) {
    char self[PATH_MAX], n[24];
    int said[2];
    if (!lyn_own_path(self, sizeof(self)) || pipe(said) != 0) return false;
    snprintf(n, sizeof(n), "%zu", index);
    char *const argv[] = {LYN_TOOL, "test", app->root_dir, "--one", n, NULL};
    fflush(NULL);
    r->pid = fork();
    if (r->pid == 0) {
        if (said[1] != 3) dup2(said[1], 3);
        for (int i = 4; i < 4096; i++) close(i);
        execv(self, argv);
        _exit(127);
    }
    close(said[1]);
    r->fd = said[0];
    fcntl(r->fd, F_SETFD, FD_CLOEXEC);
    if (r->pid < 0) close(r->fd);
    return r->pid > 0;
}

/* Waits for its end, and says how it went */
static bool finish(LynApp *app, Run *r) {
    int state = 0;
    LynBuf why;
    lynbuf_init(&why);
    char part[4096];
    for (ssize_t n; (n = read(r->fd, part, sizeof(part))) > 0 || (n < 0 && errno == EINTR);) if (n > 0) lynbuf_append(&why, part, (size_t)n);
    close(r->fd);
    while (waitpid(r->pid, &state, 0) < 0 && errno == EINTR) {}
    bool good = WIFEXITED(state) && WEXITSTATUS(state) == 0;
    if (good) printf("ok    %s\n", r->c->name);
    else {
        printf("FAIL  %s\n", r->c->name);
        if (why.len) {
            char *safe = lyn_mask_message(&app->env, why.data);
            printf("      ");
            for (const char *p = safe; *p; p++) { putchar(*p); if (*p == '\n') printf("      "); }
            putchar('\n');
            free(safe);
        } else if (WIFSIGNALED(state)) printf("      %s: %s\n", r->file, WTERMSIG(state) == SIGALRM ? "it took longer than a minute" : strsignal(WTERMSIG(state)));
        else printf("      %s: the process ended with %d\n", r->file, WIFEXITED(state) ? WEXITSTATUS(state) : -1);
    }
    fflush(stdout);
    lynbuf_free(&why);
    return good;
}

int lyn_test_run(const char *dir, const char *word) {
    enum { AT_ONCE = 4 };
    LynApp *app = load(dir); /* compiles, and says which tests there are */
    if (!app) return 1;
    size_t *todo = (size_t *)calloc(g_all.n + 1, sizeof(size_t)), n = 0, begun = 0, bad = 0;
    for (size_t i = 0; i < g_all.n; i++) if (by_word(&g_all.c[i], lyn_paths_rel(app->paths, g_all.c[i].file), word)) todo[n++] = i;
    Run run[AT_ONCE];
    for (size_t done = 0; done < n; done++) { /* four at once, told in their order */
        for (; begun < n && begun < done + AT_ONCE; begun++) {
            Run *r = &run[begun % AT_ONCE];
            r->c = &g_all.c[todo[begun]];
            r->file = lyn_paths_rel(app->paths, r->c->file);
            if (!start(app, todo[begun], r)) r->pid = -1;
        }
        Run *r = &run[done % AT_ONCE];
        if (r->pid < 0) { printf("FAIL  %s\n      no process could be started for it\n", r->c->name); bad++; }
        else bad += !finish(app, r);
    }
    if (!n) printf("%s\n", g_all.n ? "No test has this in its name or file" : "No " LYN_SAY_TEST_CASE " in tests/*" LYN_EXT);
    else printf("%zu passed, %zu failed\n", n - bad, bad);
    free(todo);
    lyn_app_free(app);
    return bad || !n ? 1 : 0;
}
