/* The language server. A page gets what Lyn finds in it and then what Blood's compiler finds in the Blood that Lyn makes of it
 * (`blood check`): names that aren't declared, types that don't fit. Blood runs on a thread of its own a while after the last
 * change, so the server keeps answering; its messages come back to their places in the source. The page is read together with
 * the other files of its app (the folder with lyn.json), as `lynb check` does, so names of other files are known. */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_lang.h"
#include "lyn_compiler.h"
#include "lyn_core.h"
#include "lyn_project.h"
#include "lyn_runtime_files.h"
#include "lyn_ascii.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define LSP_TIMEOUT_MS 15000
#define LSP_DEBOUNCE_MS 300

static LynVal *g_open_docs = NULL;     /* uri -> text */
static bool g_async = false;           /* the thread that checks runs */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;  /* the open documents, what is due, the compiler of Lyn, which does one thing at a time */
static pthread_mutex_t g_out_mu = PTHREAD_MUTEX_INITIALIZER; /* stdout */
static pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
static LynVal *g_due = NULL;           /* uri -> when to check it (ms) */
static LynVal *g_gen = NULL;           /* uri -> how many times it changed: an older result isn't published */
static LynVal *g_lyn_said = NULL;      /* uri -> true when what was published last are errors of Lyn */
static atomic_bool g_stop;
static char g_tmp[PATH_MAX];           /* a folder of this server: the Blood that it checks */
static bool g_tmp_failed = false, g_blood_missing = false, g_blood_late = false;

static void lsp_send(const LynVal *obj);

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* file:///a/b%20c.lynb -> /a/b c.lynb; NULL for another kind of uri */
static char *uri_path(const char *uri) {
    if (!uri || strncmp(uri, "file://", 7) != 0) return NULL;
    const char *p = uri + 7;
    if (strncmp(p, "localhost/", 10) == 0) p += 9;
    if (*p != '/') return NULL;
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    for (; *p; p++) {
        if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            char h[3] = {p[1], p[2], 0};
            int c = (int)strtol(h, NULL, 16);
            if (c == 0) { lynbuf_free(&b); return NULL; }
            lynbuf_putc(&b, (char)c);
            p += 2;
        } else lynbuf_putc(&b, *p);
    }
    return lynbuf_steal(&b);
}

/* The folder through realpath, as the app sees it; the file needn't exist */
static char *norm_path(const char *path) {
    const char *sl = strrchr(path, '/');
    char dir[PATH_MAX], real[PATH_MAX];
    if (!sl || (size_t)(sl - path) >= sizeof(dir)) return lyn_strdup(path);
    memcpy(dir, path, (size_t)(sl - path));
    dir[sl - path] = '\0';
    if (!*dir) strcpy(dir, "/");
    if (!realpath(dir, real)) return lyn_strdup(path);
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%s/%s", strcmp(real, "/") == 0 ? "" : real, sl + 1);
    return lynbuf_steal(&b);
}

/* The nearest folder above the file with a lyn.json, or NULL */
static char *app_root(const char *file) {
    char dir[PATH_MAX], probe[PATH_MAX + 16];
    snprintf(dir, sizeof(dir), "%s", file);
    for (int i = 0; i < 15; i++) {
        char *sl = strrchr(dir, '/');
        if (!sl) return NULL;
        if (sl == dir) sl[1] = '\0'; else *sl = '\0';
        snprintf(probe, sizeof(probe), "%s/lyn.json", strcmp(dir, "/") == 0 ? "" : dir);
        struct stat st;
        if (stat(probe, &st) == 0 && S_ISREG(st.st_mode)) return lyn_strdup(dir);
        if (strcmp(dir, "/") == 0) return NULL;
    }
    return NULL;
}

/* The files of the app that a document belongs to, with what is open in the editor as it is there */
typedef struct {
    char *file, *root; /* root NULL: in no app, the file alone */
    LynVal *files, *opened;
    const char **paths, **sources;
    size_t n;
} LspApp;

static void app_free(LspApp *d) {
    free(d->file); free(d->root); free(d->paths); free(d->sources);
    lyn_free(d->files); lyn_free(d->opened);
    memset(d, 0, sizeof(*d));
}
static void app_of(const char *uri, const char *text, LspApp *d) {
    memset(d, 0, sizeof(*d));
    char *path = uri_path(uri);
    d->file = path ? norm_path(path) : lyn_strdup(uri);
    d->root = path ? app_root(d->file) : NULL;
    free(path);
    d->files = lyn_arr();
    d->opened = lyn_obj(); /* path -> the text in the editor */
    if (d->root) {
        LynPaths *where = (LynPaths *)calloc(1, sizeof(LynPaths));
        lyn_paths_resolve(d->root, NULL, where, false);
        lyn_project_sources(where, d->files);
        lyn_c_helper_files(where, d->files);
        free(where);
    }
    size_t n = lyn_arr_len(d->files), at = (size_t)-1;
    d->paths = (const char **)calloc(n + 2, sizeof(char *));
    d->sources = (const char **)calloc(n + 2, sizeof(char *));
    for (size_t i = 0; i < n; i++) {
        d->paths[i] = lyn_as_str(lyn_arr_get(d->files, i), "");
        if (strcmp(d->paths[i], d->file) == 0) at = i;
    }
    if (at == (size_t)-1) { at = n; d->paths[n++] = d->file; } /* not where the app looks: still with the names of the app */
    for (size_t i = 0; g_open_docs && i < g_open_docs->u.o.len; i++) {
        char *p = uri_path(g_open_docs->u.o.entries[i].key), *np = p ? norm_path(p) : NULL;
        if (np) lyn_obj_set_str(d->opened, np, lyn_as_str(g_open_docs->u.o.entries[i].val, ""));
        free(p); free(np);
    }
    if (text) lyn_obj_set_str(d->opened, d->file, text);
    for (size_t i = 0; i < n; i++) d->sources[i] = lyn_obj_get_str(d->opened, d->paths[i], NULL);
    d->n = n;
}

static LynVal *mk_notification(const char *uri, LynVal *diags) {
    LynVal *notif = lyn_obj(), *params = lyn_obj();
    lyn_obj_set_str(notif, "jsonrpc", "2.0");
    lyn_obj_set_str(notif, "method", "textDocument/publishDiagnostics");
    lyn_obj_set_str(params, "uri", uri ? uri : "");
    lyn_obj_set(params, "diagnostics", diags);
    lyn_obj_set(notif, "params", params);
    return notif;
}

static void publish(const char *uri, LynVal *diags) {
    LynVal *n = mk_notification(uri, diags);
    lsp_send(n);
    lyn_free(n);
}

/* ---------------- Blood ---------------- */

static void rm_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *dp = opendir(path);
        struct dirent *de;
        while (dp && (de = readdir(dp))) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char sub[PATH_MAX + 260];
            snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name);
            rm_tree(sub);
        }
        if (dp) closedir(dp);
        rmdir(path);
    } else unlink(path);
}

static bool ensure_tmp(void) {
    if (*g_tmp) return true;
    if (g_tmp_failed) return false;
    const char *t = getenv("TMPDIR");
    char tmpl[PATH_MAX];
    snprintf(tmpl, sizeof(tmpl), "%s/lynb-lsp-XXXXXX", t && *t ? t : "/tmp");
    if (!mkdtemp(tmpl)) {
        g_tmp_failed = true;
        fprintf(stderr, "[lyn lsp] %s can't be made, so the editor shows only what Lyn finds\n", tmpl);
        return false;
    }
    snprintf(g_tmp, sizeof(g_tmp), "%s", tmpl);
    return true;
}

enum { RUN_OK = 0, RUN_FAILED = 1, RUN_CANT = -1, RUN_LATE = -2 };

/* Without a shell, stdin from /dev/null, in a process group of its own so that a compiler that takes too long goes
 * with everything it started */
static int run_for(const char *dir, char *const argv[], LynBuf *out, int ms) {
    int fd[2];
    if (pipe(fd) != 0) return RUN_CANT;
    fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    size_t ne = 0;
    while (environ && environ[ne]) ne++;
    char **envp = (char **)calloc(ne + 2, sizeof(char *));
    size_t k = 0;
    for (size_t i = 0; i < ne; i++) if (strncmp(environ[i], "LC_ALL=", 7) != 0) envp[k++] = environ[i];
    envp[k++] = (char *)"LC_ALL=C"; /* messages in English,  */
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 2);
    posix_spawn_file_actions_addclose(&fa, fd[1]);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations" /* (its new name isn't there on older systems) */
    posix_spawn_file_actions_addchdir_np(&fa, dir);
#pragma GCC diagnostic pop
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&at, 0);
    pid_t pid = 0;
    int e = posix_spawnp(&pid, argv[0], &fa, &at, argv, envp);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    free(envp);
    close(fd[1]);
    if (e != 0) { close(fd[0]); return RUN_CANT; }
    int64_t end = now_ms() + ms;
    bool late = false;
    for (;;) {
        int64_t left = end - now_ms();
        if (left <= 0 || atomic_load(&g_stop)) { late = true; break; }
        struct pollfd p = {.fd = fd[0], .events = POLLIN};
        int r = poll(&p, 1, left > 100 ? 100 : (int)left);
        if (r < 0 && errno != EINTR) break;
        if (r <= 0) continue;
        char buf[4096];
        ssize_t n = read(fd[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (out->len < (1u << 20)) lynbuf_append(out, buf, (size_t)n);
    }
    if (late) { kill(-pid, SIGKILL); kill(pid, SIGKILL); }
    close(fd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    if (late) return RUN_LATE;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0) return RUN_OK;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 127) return RUN_CANT;
    return RUN_FAILED;
}

/* Blood's compiler in the folder dir: 0 all right, 1 it said something, less than 0: not there, or too slow */
static int run_blood(const char *dir, char *const argv[], LynBuf *out) {
    int rc = run_for(dir, argv, out, LSP_TIMEOUT_MS);
    if (rc == RUN_CANT && !g_blood_missing) {
        fprintf(stderr, "[lyn lsp] %s can't be started, so the editor shows only what Lyn finds. Lyn needs exactly Blood " LYN_BLOOD_VERSION ": put it on the PATH, or name it in LYN_BLOOD\n", argv[0]);
        g_blood_missing = true;
    } else if (rc == RUN_LATE && !g_blood_late && !atomic_load(&g_stop)) {
        fprintf(stderr, "[lyn lsp] %s took more than %d s: stopped\n", argv[0], LSP_TIMEOUT_MS / 1000);
        g_blood_late = true;
    }
    return rc;
}

/* The same with g_mu let go of: the server goes on answering */
static int run_waiting(const char *dir, char *const argv[], LynBuf *out) {
    pthread_mutex_unlock(&g_mu);
    int rc = run_blood(dir, argv, out);
    pthread_mutex_lock(&g_mu);
    return rc;
}

/* The place of a mistake as an editor counts it: lines from 0, characters in UTF-16 */
static void place(LynVal *range, const char *key, const char *text, size_t at) {
    int64_t line = 0, ch = 0;
    for (size_t i = 0; i < at && text[i]; i++) {
        const unsigned char c = (unsigned char)text[i];
        if (c == '\n') { line++; ch = 0; }
        else if ((c & 0xC0) != 0x80) ch += c >= 0xF0 ? 2 : 1;
    }
    LynVal *o = lyn_obj();
    lyn_obj_set_int(o, "line", line);
    lyn_obj_set_int(o, "character", ch);
    lyn_obj_set(range, key, o);
}
/* Those of `errors` that are about this file, as an editor wants them. One without an end is about its whole line */
static void add_diagnostics(LynVal *to, const LynVal *errors, const char *file, const char *text, const char *who) {
    for (size_t i = 0; i < lyn_arr_len(errors); i++) {
        const LynVal *e = lyn_arr_get(errors, i);
        if (strcmp(lyn_obj_get_str(e, "file", ""), file) != 0) continue;
        size_t at = (size_t)lyn_obj_get_int(e, "at", 0), end = (size_t)lyn_obj_get_int(e, "end", 0);
        if (!lyn_obj_has(e, "at")) {
            const char *p = text;
            for (int64_t line = lyn_obj_get_int(e, "line", 1); line > 1 && strchr(p, '\n'); line--) p = strchr(p, '\n') + 1;
            p += strspn(p, " \t");
            at = (size_t)(p - text);
            end = at + strcspn(p, "\r\n");
        }
        LynVal *d = lyn_obj(), *range = lyn_obj();
        place(range, "start", text, at);
        place(range, "end", text, end > at ? end : at + 1);
        lyn_obj_set(d, "range", range);
        lyn_obj_set_int(d, "severity", 1);
        lyn_obj_set_str(d, "source", who);
        lyn_obj_set_str(d, "code", lyn_obj_get_str(e, "code", ""));
        lyn_obj_set_str(d, "message", lyn_obj_get_str(e, "message", ""));
        lyn_arr_push(to, d);
    }
}

/* With g_mu held; let go of while Blood runs */
static void check_doc(const char *uri) {
    const char *open = lyn_obj_get_str(g_open_docs, uri, NULL);
    if (!open) return;
    char *text = lyn_strdup(open);
    int64_t gen = lyn_obj_get_int(g_gen, uri, 0);
    LspApp d;
    app_of(uri, text, &d);
    LynCompileResult **got = lyn_compile_files(d.root ? d.root : "", d.paths, d.sources, d.n, NULL, 0);
    LynVal *diags = lyn_arr();
    bool sound = d.root != NULL; /* with a mistake that Lyn finds anywhere, there is nothing whole for Blood to read */
    for (size_t i = 0; got && i < d.n; i++) {
        if (got[i] && lyn_arr_len(got[i]->errors)) { sound = false; add_diagnostics(diags, got[i]->errors, d.file, text, "lyn"); }
        lyn_compile_free(got[i]);
    }
    free(got);
    if (!sound || !ensure_tmp()) {
        lyn_obj_set_bool(g_lyn_said, uri, lyn_arr_len(diags) > 0);
        publish(uri, diags);
    } else {
        /* Lyn's own errors went away: they go at once, Blood's come when it is done */
        if (lyn_obj_get_bool(g_lyn_said, uri, false)) { publish(uri, lyn_arr()); lyn_obj_set_bool(g_lyn_said, uri, false); }
        const char *own = getenv("LYN_BLOOD");
        LynVal *found = lyn_blood_check(d.root, g_tmp, own && *own ? own : "blood", run_waiting);
        add_diagnostics(diags, found, d.file, text, "blood");
        lyn_free(found);
        if (lyn_obj_get_int(g_gen, uri, 0) == gen && lyn_obj_has(g_open_docs, uri)) publish(uri, diags); /* else a newer check follows */
        else lyn_free(diags);
    }
    free(text);
    app_free(&d);
}

static void *checker(void *arg) {
    (void)arg;
    pthread_mutex_lock(&g_mu);
    while (!atomic_load(&g_stop)) {
        const char *uri = NULL;
        int64_t due = 0;
        for (size_t i = 0; i < g_due->u.o.len; i++) {
            int64_t t = lyn_as_int(g_due->u.o.entries[i].val, 0);
            if (!uri || t < due) { uri = g_due->u.o.entries[i].key; due = t; }
        }
        if (!uri) { pthread_cond_wait(&g_wake, &g_mu); continue; }
        int64_t wait = due - now_ms();
        if (wait > 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += wait / 1000;
            ts.tv_nsec += (long)(wait % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&g_wake, &g_mu, &ts);
            continue;
        }
        char *u = lyn_strdup(uri);
        lyn_obj_del(g_due, u);
        check_doc(u);
        free(u);
    }
    pthread_mutex_unlock(&g_mu);
    return NULL;
}

/* With g_mu held: check this document in a while */
static void check_later(const char *uri, int64_t ms) {
    lyn_obj_set_int(g_gen, uri, lyn_obj_get_int(g_gen, uri, 0) + 1);
    lyn_obj_set_int(g_due, uri, now_ms() + ms);
    pthread_cond_signal(&g_wake);
}

static void changed(const char *uri, const char *txt, int64_t ms) {
    lyn_obj_set_str(g_open_docs, uri, txt);
    check_later(uri, ms);
}

/* What the app has: [{file, package, name, component, line, signature, doc}] */
static LynVal *names_for(const char *uri, char **file_out) {
    LspApp d;
    app_of(uri, lyn_obj_get_str(g_open_docs, uri, NULL), &d);
    LynVal *names = lyn_blood_names(d.root ? d.root : "", d.paths, d.sources, d.n);
    if (file_out) *file_out = lyn_strdup(d.file);
    app_free(&d);
    return names ? names : lyn_arr();
}

/* What stands bare in a page, and what may stand above a function */
static const char *const LYN_NAMES[][2] = {
    {"state", "let count = state(0): a value that the page follows. A handler changes it"},
    {"context", "let cart = context(\"cart\", 0): a state that the whole page shares"},
    {"Node", "What a component gives back, and what stands between its tags: children: Node"},
    {"Page.title", "Page.title(text)"},
    {"Page.description", "Page.description(text): for search engines"},
    {"Page.stylesheet", "Page.stylesheet(\"/style.css\")"},
    {"Page.status", "Page.status(201)"},
    {"Page.redirect", "Page.redirect(\"/login\"): another page instead; the rest of the function doesn't run"},
    {"Page.go", "In a handler: Page.go(\"/tickets\") opens another page"},
    {"Page.not_found", "Page.not_found(): there is no such page; the rest of the function doesn't run"},
    {"Db.all", "Db.all(\"SELECT * FROM notes WHERE owner = ?\", id) -> Vec<T>: rows as structs of the app. Values go in place of ?, never into the text"},
    {"Db.first", "Db.first(sql, values) -> Option<T>"},
    {"Db.value", "Db.value<u64>(\"SELECT count(*) FROM notes\", ()) -> Option<T>"},
    {"Db.run", "Db.run(sql, values) -> Ran { changes, id }"},
    {"Db.begin", "Db.begin() ... Db.commit()"},
    {"Db.commit", "Db.commit()"},
    {"Db.rollback", "Db.rollback()"},
    {"Db.Memory", "In a test: a database in memory, with the migrations"},
    {"Auth.user", "Auth.user<T>() -> Option<T>: who is signed in"},
    {"Auth.signed_in", "Auth.signed_in() -> bool"},
    {"Auth.login", "Auth.login(id), after Auth.verify"},
    {"Auth.logout", "Auth.logout()"},
    {"Auth.can", "Auth.can(\"orders.refund\") -> bool"},
    {"Auth.hash", "Auth.hash(password) -> str"},
    {"Auth.verify", "Auth.verify(password, hash) -> bool"},
    {"Auth.end_sessions", "Auth.end_sessions(id): signed out everywhere"},
    {"Request.param", "Request.param(\"id\") -> str: a part of the address"},
    {"Request.query", "Request.query(\"q\") -> str"},
    {"Request.header", "Request.header(name) -> str"},
    {"Request.method", "Request.method() -> str"},
    {"Request.path", "Request.path() -> str"},
    {"Request.ip", "Request.ip() -> str"},
    {"Session.get", "Session.get<T>(key) -> Option<T>"},
    {"Session.set", "Session.set(key, value)"},
    {"Session.remove", "Session.remove(key)"},
    {"Cache.get", "Cache.get<T>(key) -> Option<T>"},
    {"Cache.set", "Cache.set(key, value, seconds)"},
    {"Cache.remove", "Cache.remove(key)"},
    {"Cache.increment", "Cache.increment(key, by, seconds) -> i64"},
    {"Mail.send", "Mail.send(to, subject, text) -> bool: while developing, letters are only shown in Lyn Studio"},
    {"Storage.put", "Storage.put(path, text) -> bool"},
    {"Storage.get", "Storage.get(path) -> Option<str>"},
    {"Storage.remove", "Storage.remove(path) -> bool"},
    {"Storage.url", "Storage.url(path, seconds) -> str: an address that works for so long"},
    {"Queue.add", "Queue.add(\"letters\", value) -> i64: a function with @job(\"letters\") does it later"},
    {"Log.write", "Log.write(text): a line in the terminal"},
    {"Env.get", "Env.get(\"NAME\") -> str: what .env says"},
    {"Refused", "fail Refused { text: \"A ticket needs a name\" }: the visitor hears the text. In a handler: catch { Refused { text, .. } => ..., _ => ... }"},
    {NULL, NULL}};
static const char *const ATTRIBUTES[][2] = {
    {"auth", "@auth, @auth(\"admin\"): only who is signed in, or has the role"},
    {"permission", "@permission(\"orders.refund\"): only who has the permission"},
    {"middleware", "@middleware(\"staff_hours\"): a function of the app that gets next: Next runs around this one. Above such a function: @middleware, around every request, or @middleware(\"/staff\")"},
    {"rate_limit", "@rate_limit(\"10/60s\"): ten calls in a minute for each address"},
    {"route", "@route(\"GET\", \"/api/tickets/[id]\"): an address of its own, answered with JSON"},
    {"service", "@service(\"billing\"): runs in a process of its own with lynb serve --split"},
    {"admin", "@admin(group: \"Shop\", type: \"table\", title: \"Orders\"): a panel of Lyn Admin"},
    {"job", "@job(\"letters\"): does what Queue.add puts into the queue"},
    {"schedule", "@schedule(\"0 3 * * *\"): runs at set times"},
    {"boot", "@boot: runs once when the server starts"},
    {NULL, NULL}};
static const char *attribute(const char *name) {
    for (int i = 0; ATTRIBUTES[i][0]; i++) if (strcmp(ATTRIBUTES[i][0], name) == 0) return ATTRIBUTES[i][1];
    return NULL;
}
/* Only space before the @ of the line: an attribute is being written */
static bool in_attribute(const char *line, size_t from) {
    const char *p = line + strspn(line, " \t");
    return *p == '@' && from == (size_t)(p - line) + 1;
}

static void add_item(LynVal *items, const char *label, int kind, const char *detail) {
    LynVal *it = lyn_obj();
    lyn_obj_set_str(it, "label", label);
    lyn_obj_set_int(it, "kind", kind);
    lyn_obj_set_str(it, "detail", detail);
    lyn_arr_push(items, it);
}

/* The line before the cursor (character counts UTF-16: near enough, code before a name is ASCII), and the whole name there:
 * letters, digits, _ and dots */
static char *line_at(const char *text, const LynVal *position, size_t *at) {
    int64_t line = lyn_obj_get_int(position, "line", 0), ch = lyn_obj_get_int(position, "character", 0);
    const char *p = text;
    while (line-- > 0 && (p = strchr(p, '\n'))) p++;
    if (!p) p = "";
    size_t n = strcspn(p, "\r\n");
    *at = ch < 0 ? 0 : (size_t)ch > n ? n : (size_t)ch;
    return lyn_strndup(p, n);
}
static bool in_name(char c) { return isalnum((unsigned char)c) || c == '_' || c == '.'; }

static LynVal *answer(const LynVal *id, LynVal *result) {
    LynVal *resp = lyn_obj();
    lyn_obj_set_str(resp, "jsonrpc", "2.0");
    lyn_obj_set(resp, "id", lyn_clone(id));
    lyn_obj_set(resp, "result", result);
    return resp;
}

static LynVal *handle(const LynVal *msg, LynVal **notification_out) {
    if (notification_out) *notification_out = NULL;
    if (!msg || msg->type != LYN_OBJ) return NULL;
    if (!g_open_docs) g_open_docs = lyn_obj();

    const char *method = lyn_obj_get_str(msg, "method", "");
    LynVal *id = lyn_obj_get(msg, "id");
    LynVal *params = lyn_obj_get(msg, "params");

    if (strcmp(method, "initialize") == 0) {
        LynVal *resp = lyn_obj();
        lyn_obj_set_str(resp, "jsonrpc", "2.0");
        lyn_obj_set(resp, "id", lyn_clone(id));
        LynVal *res = lyn_obj(), *caps = lyn_obj(), *comp = lyn_obj(), *trigs = lyn_arr(), *info = lyn_obj();
        lyn_obj_set_int(caps, "textDocumentSync", 1);
        lyn_obj_set_bool(caps, "hoverProvider", true);
        lyn_obj_set_bool(caps, "documentSymbolProvider", true);
        lyn_obj_set_bool(caps, "definitionProvider", true);
        lyn_arr_push(trigs, lyn_str("@")); lyn_arr_push(trigs, lyn_str(".")); lyn_arr_push(trigs, lyn_str("<"));
        lyn_obj_set(comp, "triggerCharacters", trigs);
        lyn_obj_set(caps, "completionProvider", comp);
        lyn_obj_set(res, "capabilities", caps);
        lyn_obj_set_str(info, "name", "lyn-blood-lsp");
        lyn_obj_set_str(info, "version", LYN_C_VERSION);
        lyn_obj_set(res, "serverInfo", info);
        lyn_obj_set(resp, "result", res);
        return resp;
    }

    if (strcmp(method, "textDocument/didOpen") == 0) {
        LynVal *td = lyn_obj_get(params, "textDocument");
        if (td) {
            const char *uri = lyn_obj_get_str(td, "uri", "");
            const char *txt = lyn_obj_get_str(td, "text", "");
            changed(uri, txt, 0);
        }
        return NULL;
    }

    if (strcmp(method, "textDocument/didChange") == 0) {
        LynVal *td = lyn_obj_get(params, "textDocument");
        LynVal *changes = lyn_obj_get(params, "contentChanges");
        if (td && lyn_arr_len(changes) > 0) {
            const char *uri = lyn_obj_get_str(td, "uri", "");
            const char *txt = lyn_obj_get_str(lyn_arr_get(changes, 0), "text", "");
            changed(uri, txt, LSP_DEBOUNCE_MS);
        }
        return NULL;
    }

    if (strcmp(method, "textDocument/didClose") == 0) { /* what it said goes, too */
        const char *uri = lyn_obj_get_str(lyn_obj_get(params, "textDocument"), "uri", "");
        if (*uri) {
            lyn_obj_del(g_open_docs, uri);
            if (g_async) { lyn_obj_del(g_due, uri); lyn_obj_set_int(g_gen, uri, lyn_obj_get_int(g_gen, uri, 0) + 1); lyn_obj_del(g_lyn_said, uri); }
            if (notification_out) *notification_out = mk_notification(uri, lyn_arr());
        }
        return NULL;
    }

    const char *uri = lyn_obj_get_str(lyn_obj_get(params, "textDocument"), "uri", ""), *text = lyn_obj_get_str(g_open_docs, uri, "");
    if (strcmp(method, "textDocument/documentSymbol") == 0) {
        char *file = NULL;
        LynVal *names = names_for(uri, &file), *syms = lyn_arr();
        for (size_t i = 0; i < lyn_arr_len(names); i++) {
            const LynVal *of = lyn_arr_get(names, i);
            if (strcmp(lyn_obj_get_str(of, "file", ""), file) != 0) continue;
            int64_t line = lyn_obj_get_int(of, "line", 0);
            LynVal *s = lyn_obj(), *range = lyn_obj(), *from = lyn_obj(), *to = lyn_obj();
            lyn_obj_set_int(from, "line", line); lyn_obj_set_int(from, "character", 0);
            lyn_obj_set_int(to, "line", line); lyn_obj_set_int(to, "character", 80);
            lyn_obj_set(range, "start", from); lyn_obj_set(range, "end", to);
            lyn_obj_set_str(s, "name", lyn_obj_get_str(of, "name", ""));
            lyn_obj_set_int(s, "kind", lyn_obj_get_bool(of, "component", false) ? 5 : 12); /* a class, a function */
            lyn_obj_set(s, "range", range);
            lyn_obj_set(s, "selectionRange", lyn_clone(range));
            lyn_arr_push(syms, s);
        }
        free(file);
        lyn_free(names);
        return answer(id, syms);
    }

    if (strcmp(method, "textDocument/completion") == 0) {
        size_t at;
        char *line = line_at(text, lyn_obj_get(params, "position"), &at), *file = NULL;
        line[at] = '\0';
        size_t from = at;
        while (from && in_name(line[from - 1])) from--;
        const char *word = line + from;
        LynVal *items = lyn_arr();
        if (in_attribute(line, from)) for (int i = 0; ATTRIBUTES[i][0]; i++) add_item(items, ATTRIBUTES[i][0], 10, ATTRIBUTES[i][1]);
        else {
            const bool tag = from && line[from - 1] == '<';
            const char *dot = strrchr(word, '.');
            const size_t before = dot ? (size_t)(dot - word) + 1 : 0; /* after "Db." only its names, without it */
            for (int i = 0; !tag && LYN_NAMES[i][0]; i++)
                if (strncmp(LYN_NAMES[i][0], word, before) == 0) add_item(items, LYN_NAMES[i][0] + before, strcmp(LYN_NAMES[i][0], "Node") == 0 ? 22 : 3, LYN_NAMES[i][1]);
            LynVal *names = names_for(uri, &file);
            const char *here = "";
            for (size_t i = 0; i < lyn_arr_len(names); i++) if (strcmp(lyn_obj_get_str(lyn_arr_get(names, i), "file", ""), file) == 0) here = lyn_obj_get_str(lyn_arr_get(names, i), "package", "");
            for (size_t i = 0; i < lyn_arr_len(names); i++) {
                const LynVal *of = lyn_arr_get(names, i);
                const char *pkg = lyn_obj_get_str(of, "package", "");
                char full[300];
                snprintf(full, sizeof(full), "%s%s%s", strcmp(pkg, here) ? pkg : "", strcmp(pkg, here) ? "." : "", lyn_obj_get_str(of, "name", ""));
                if ((tag && !lyn_obj_get_bool(of, "component", false)) || strncmp(full, word, before) != 0) continue;
                add_item(items, full + before, lyn_obj_get_bool(of, "component", false) ? 7 : lyn_obj_get_bool(of, "type", false) ? 22 : 3, lyn_obj_get_str(of, "signature", ""));
            }
            lyn_free(names);
        }
        free(line);
        free(file);
        return answer(id, items);
    }

    if (strcmp(method, "textDocument/hover") == 0 || strcmp(method, "textDocument/definition") == 0) {
        const bool hover = method[13] == 'h';
        size_t at, from, to;
        char *line = line_at(text, lyn_obj_get(params, "position"), &at), *file = NULL;
        for (from = at; from && in_name(line[from - 1]); from--) { }
        for (to = at; line[to] && in_name(line[to]) && line[to] != '.'; to++) { } /* on `Db` of Db.all it is the service */
        const bool attr = in_attribute(line, from);
        line[to] = '\0';
        const char *word = line + from;
        LynBuf b;
        lynbuf_init(&b);
        LynVal *place = NULL;
        if (attr && attribute(word)) lynbuf_puts(&b, attribute(word));
        for (int i = 0; !b.len && *word && LYN_NAMES[i][0]; i++) if (strcmp(LYN_NAMES[i][0], word) == 0) lynbuf_appendf(&b, "**%s**: %s", word, LYN_NAMES[i][1]);
        if (!b.len && *word) {
            LynVal *names = names_for(uri, &file);
            const char *here = "";
            for (size_t i = 0; i < lyn_arr_len(names); i++) if (strcmp(lyn_obj_get_str(lyn_arr_get(names, i), "file", ""), file) == 0) here = lyn_obj_get_str(lyn_arr_get(names, i), "package", "");
            for (size_t i = 0; !place && i < lyn_arr_len(names); i++) {
                const LynVal *of = lyn_arr_get(names, i);
                const char *pkg = lyn_obj_get_str(of, "package", ""), *name = lyn_obj_get_str(of, "name", "");
                char full[300];
                snprintf(full, sizeof(full), "%s.%s", pkg, name);
                if (strcmp(full, word) != 0 && (strcmp(name, word) != 0 || strcmp(pkg, here) != 0)) continue;
                lynbuf_appendf(&b, "```blood\n%s\n```\n%s", lyn_obj_get_str(of, "signature", ""), lyn_obj_get_str(of, "doc", ""));
                place = lyn_obj();
                LynBuf u;
                lynbuf_init(&u);
                lynbuf_puts(&u, "file://");
                for (const char *p = lyn_obj_get_str(of, "file", ""); *p; p++) if (isalnum((unsigned char)*p) || strchr("/._-~", *p)) lynbuf_putc(&u, *p); else lynbuf_appendf(&u, "%%%02X", (unsigned char)*p);
                lyn_obj_set_str(place, "uri", u.data);
                lynbuf_free(&u);
                LynVal *range = lyn_obj(), *start = lyn_obj();
                lyn_obj_set_int(start, "line", lyn_obj_get_int(of, "line", 0)); lyn_obj_set_int(start, "character", 0);
                lyn_obj_set(range, "start", start); lyn_obj_set(range, "end", lyn_clone(start));
                lyn_obj_set(place, "range", range);
            }
            lyn_free(names);
        }
        free(line);
        free(file);
        LynVal *res = NULL;
        if (hover && b.len) {
            LynVal *contents = lyn_obj();
            res = lyn_obj();
            lyn_obj_set_str(contents, "kind", "markdown");
            lyn_obj_set_str(contents, "value", b.data);
            lyn_obj_set(res, "contents", contents);
        } else if (!hover && place) { res = place; place = NULL; }
        lynbuf_free(&b);
        lyn_free(place);
        return answer(id, res ? res : lyn_null());
    }

    if (strcmp(method, "shutdown") == 0) {
        LynVal *resp = lyn_obj();
        lyn_obj_set_str(resp, "jsonrpc", "2.0");
        lyn_obj_set(resp, "id", lyn_clone(id));
        lyn_obj_set(resp, "result", lyn_null());
        return resp;
    }
    if (id && *method) { /* a request always gets an answer, or the editor waits for it */
        LynVal *resp = lyn_obj(), *error = lyn_obj();
        lyn_obj_set_str(resp, "jsonrpc", "2.0");
        lyn_obj_set(resp, "id", lyn_clone(id));
        lyn_obj_set_int(error, "code", -32601);
        lyn_obj_set_str(error, "message", "Method not found");
        lyn_obj_set(resp, "error", error);
        return resp;
    }
    return NULL;
}

static void lsp_send(const LynVal *obj) {
    if (!obj) return;
    char *js = lyn_json_stringify(obj);
    pthread_mutex_lock(&g_out_mu);
    fprintf(stdout, "Content-Length: %zu\r\n\r\n%s", strlen(js), js);
    fflush(stdout);
    pthread_mutex_unlock(&g_out_mu);
    free(js);
}

static void on_signal(int sig) { (void)sig; atomic_store(&g_stop, true); }

int lynb_lsp(void) {
    char line[1024];
    pthread_t th;
    if (!g_open_docs) g_open_docs = lyn_obj();
    g_due = lyn_obj(); g_gen = lyn_obj(); g_lyn_said = lyn_obj();
    atomic_store(&g_stop, false);
    /* Stopped by a signal (editors send exit, then kill), the server still cleans up its folder: without SA_RESTART
     * the read in the loop below returns. The checking thread leaves the signals to this one. */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM); sigaddset(&block, SIGINT); sigaddset(&block, SIGHUP);
    pthread_sigmask(SIG_BLOCK, &block, &old);
    g_async = pthread_create(&th, NULL, checker, NULL) == 0;
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    while (!atomic_load(&g_stop) && fgets(line, sizeof(line), stdin)) {
        if (lyn_strncasecmp(line, "Content-Length:", 15) != 0) continue;
        size_t len = (size_t)strtoull(line + 15, NULL, 10);
        while (fgets(line, sizeof(line), stdin)) {
            if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) break;
        }
        if (len == 0 || len > 16 * 1024 * 1024) continue;
        char *body = (char *)malloc(len + 1);
        if (fread(body, 1, len, stdin) != len) { free(body); break; }
        body[len] = '\0';
        char eb[128] = "";
        LynVal *msg = lyn_json_parse(body, eb, sizeof(eb));
        free(body);
        if (!msg) continue;
        const char *m = lyn_obj_get_str(msg, "method", "");
        if (strcmp(m, "exit") == 0) { lyn_free(msg); break; }
        LynVal *notif = NULL;
        pthread_mutex_lock(&g_mu);
        LynVal *resp = handle(msg, &notif);
        pthread_mutex_unlock(&g_mu);
        if (resp) { lsp_send(resp); lyn_free(resp); }
        if (notif) { lsp_send(notif); lyn_free(notif); }
        lyn_free(msg);
    }
    if (g_async) {
        pthread_mutex_lock(&g_mu);
        atomic_store(&g_stop, true);
        pthread_cond_broadcast(&g_wake);
        pthread_mutex_unlock(&g_mu);
        pthread_join(th, NULL);
        g_async = false;
    }
    if (*g_tmp) { rm_tree(g_tmp); g_tmp[0] = '\0'; }
    lyn_free(g_open_docs); g_open_docs = NULL;
    lyn_free(g_due); lyn_free(g_gen); lyn_free(g_lyn_said);
    g_due = g_gen = g_lyn_said = NULL;
    return 0;
}
