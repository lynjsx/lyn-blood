/* The server's way to the compiler, which is written in Blood (compiler/export.blood). JSON goes to and fro. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_compiler.h"
#include "lyn_core.h"
#include "lyn_blood.h"
#include "lyn_runtime_files.h"
#include "lyn_sandbox.h"
#include "lyn_ascii.h"
#include "lyn_crypto.h"
#include "lyn_lang.h"
#include "lyn_project.h"
#include "lyn_serve.h"
#include "lyn_runtime.h"

#if defined(__APPLE__)
#define LYN_LIB_END "dylib"
#else
#define LYN_LIB_END "so"
#endif

#include <sys/file.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* compiler/export.blood and compiler/bridge.c: the compiler is a library made of Blood */
extern int lynbc_bridge(uint64_t give);
extern int lynbc_compile(uint64_t what, const uint8_t *in, size_t n);
extern int blood_last_trap_code(void);
extern const char *blood_last_trap_msg(void);

static const char *g_reads_only;
void lyn_cc_reads_only(const char *dir) { g_reads_only = dir; }

static int g_ended; /* how the last one ended: 127 when it couldn't be started */
static bool run_in(const char *dir, char *const argv[], LynBuf *out) {
    int fd[2];
    if (pipe(fd) != 0) return false;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); return false; }
    if (pid == 0) {
        setenv("LC_ALL", "C", 1);
        close(fd[0]);
        dup2(fd[1], STDOUT_FILENO);
        dup2(fd[1], STDERR_FILENO);
        close(fd[1]);
        if (dir && chdir(dir) != 0) _exit(127);
        char why[300] = "";
        if (g_reads_only && !lyn_sandbox_compiler(g_reads_only, argv[0], why, sizeof(why))) {
            fprintf(stderr, "The compiler wasn't started: it can't be kept from other files (%s)\n", why);
            _exit(127);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fd[1]);
    char buf[4096];
    ssize_t n;
    while ((n = read(fd[0], buf, sizeof(buf))) > 0 || (n < 0 && errno == EINTR)) if (n > 0 && out) lynbuf_append(out, buf, (size_t)n);
    close(fd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    g_ended = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    return g_ended == 0;
}
bool lyn_run_cc(char *const argv[], LynBuf *out) { return run_in(NULL, argv, out); }

static LynVal *parse(char *json) {
    char why[200] = "";
    LynVal *v = json ? lyn_json_parse_ex(json, strlen(json), 256u << 20, 400, why, sizeof(why)) : NULL;
    if (!v) fprintf(stderr, "[lyn] the compiler gave JSON that can't be read: %s\n", why);
    free(json);
    return v;
}

static LynCompileResult **results(LynVal *got, size_t n) {
    LynCompileResult **out = (LynCompileResult **)calloc(n + 1, sizeof(*out));
    LynVal *all = lyn_obj_get(got, "files");
    for (size_t i = 0; i < n; i++) {
        LynVal *r = lyn_arr_get(all, i);
        out[i] = (LynCompileResult *)calloc(1, sizeof(LynCompileResult));
        out[i]->ast = r ? lyn_clone(lyn_obj_get(r, "ast")) : lyn_obj();
        out[i]->errors = r ? lyn_clone(lyn_obj_get(r, "errors")) : lyn_arr();
        out[i]->c_src = lyn_strdup(r ? lyn_obj_get_str(r, "blood", "") : "");
        out[i]->js_src = lyn_strdup(r ? lyn_obj_get_str(r, "js", "") : "");
        out[i]->ok = r && lyn_obj_get_bool(r, "ok", false);
    }
    return out;
}

/* ---- the compiler ---- */
static LynBuf *g_answer;
static void given(const uint8_t *p, size_t n) { if (g_answer) lynbuf_append(g_answer, (const char *)p, n); }
static void put_text(LynBuf *b, const char *s, size_t n) { lynbuf_appendf(b, "%zu\n", n); lynbuf_append(b, s, n); }

/* One app at a time: Blood's part has no state of its own, but the answer comes back through one place */
static pthread_mutex_t g_one = PTHREAD_MUTEX_INITIALIZER;
static LynVal *ask_for(int what, const char *root, const char *const *paths, const char *const *sources, size_t n, const char *const *helpers, size_t nh) {
    LynBuf in, out;
    lynbuf_init(&in);
    lynbuf_init(&out);
    put_text(&in, *root ? "0" : "1", 1);
    lynbuf_appendf(&in, "%zu\n", n + nh);
    const size_t skip = strlen(root);
    for (size_t i = 0; i < n + nh; i++) {
        const char *path = i < n ? paths[i] : helpers[i - n], *rel = path;
        size_t len = 0;
        const char *open = i < n && sources ? sources[i] : NULL; /* as it is in an editor */
        char *raw = open ? NULL : lyn_read_file_alloc(path, &len);
        const char *src = open ? open : raw ? raw : "";
        if (open) len = strlen(src);
        if (skip && strncmp(path, root, skip) == 0 && path[skip] == '/') rel = path + skip + 1;
        else if (!skip) rel = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
        put_text(&in, path, strlen(path));
        put_text(&in, rel, strlen(rel));
        put_text(&in, src, len);
        free(raw);
    }
    pthread_mutex_lock(&g_one);
    static bool ready;
    if (!ready) { lynbc_bridge((uint64_t)(uintptr_t)given); ready = true; }
    g_answer = &out;
    int ok = lynbc_compile((uint64_t)what, (const uint8_t *)in.data, in.len);
    g_answer = NULL;
    if (!ok) {
        const char *m = blood_last_trap_msg();
        fprintf(stderr, "[lyn] The compiler of Lyn stopped (that is a fault in Lyn, not in your app): %s\n", m && *m ? m : "no reason");
    }
    pthread_mutex_unlock(&g_one);
    lynbuf_free(&in);
    char *json = lynbuf_steal(&out);
    if (!ok) { free(json); json = NULL; }
    LynVal *got = parse(json);
    if (got) return got;
    /* every file has an error, so that nothing runs */
    got = lyn_obj();
    LynVal *l = lyn_arr();
    for (size_t i = 0; i < n; i++) {
        LynVal *r = lyn_obj(), *es = lyn_arr(), *e = lyn_obj();
        lyn_obj_set_str(e, "file", paths[i]);
        lyn_obj_set_int(e, "line", 1);
        lyn_obj_set_int(e, "col", 1);
        lyn_obj_set_str(e, "code", "LYN");
        lyn_obj_set_str(e, "message", "The compiler of Lyn stopped here: a fault in Lyn, not in your app. What it says is in the terminal");
        lyn_arr_push(es, e);
        lyn_obj_set(r, "errors", es);
        lyn_obj_set(r, "ast", lyn_obj());
        lyn_arr_push(l, r);
    }
    lyn_obj_set(got, "files", l);
    return got;
}
static LynVal *ask_compiler(const char *root, const char *const *paths, const char *const *sources, size_t n, const char *const *helpers, size_t nh) {
    return ask_for(1, root, paths, sources, n, helpers, nh);
}
LynVal *lyn_blood_names(const char *root, const char *const *paths, const char *const *sources, size_t n) { return ask_for(2, root, paths, sources, n, NULL, 0); }

static LynVal *g_made; /* the Blood of the app that was read last: lyn_blood_build builds it */
LynCompileResult **lyn_compile_files(const char *root, const char *const *paths, const char *const *sources, size_t n, const char *const *helpers, size_t nh) {
    LynVal *got = ask_compiler(root, paths, sources, n, helpers, nh);
    LynCompileResult **r = results(got, n);
    if (*root) { lyn_free(g_made); g_made = lyn_clone(lyn_obj_get(got, "made")); }
    lyn_free(got);
    return r;
}
static LynCompileResult *one(const char *path, const char *const *source) {
    LynVal *got = ask_compiler("", &path, source, 1, NULL, 0);
    LynCompileResult **r = results(got, 1), *first = r[0];
    lyn_free(got);
    free(r);
    return first;
}
LynCompileResult *lyn_compile_source(const char *source, const char *filename) { return one(filename, &source); }
LynCompileResult *lyn_compile_file(const char *filepath) { return one(filepath, NULL); }
void lyn_compile_free(LynCompileResult *r) {
    if (!r) return;
    lyn_free(r->ast);
    lyn_free(r->errors);
    free(r->c_src);
    free(r->js_src);
    free(r);
}
LynVal *lyn_graph_files(const char *root, const char *const *paths, size_t n, const char *const *helpers, size_t nh) {
    (void)root; (void)paths; (void)n; (void)helpers; (void)nh;
    return lyn_obj(); /* (not made yet: the graph of the components in Studio) */
}

/* ================= Places in the made Blood ================= */

typedef struct { int line, col, src_line; } Seg;
typedef struct { char *made, *src; Seg *segs; size_t n; } MapFile;
static MapFile *g_map;
static size_t g_map_n;
static char g_root[PATH_MAX];

static void read_map(const char *lib, const char *root) {
    for (size_t i = 0; i < g_map_n; i++) { free(g_map[i].made); free(g_map[i].src); free(g_map[i].segs); }
    free(g_map);
    g_map = NULL;
    g_map_n = 0;
    snprintf(g_root, sizeof(g_root), "%s", root);
    char path[PATH_MAX + 8], line[PATH_MAX * 2];
    snprintf(path, sizeof(path), "%s.map", lib);
    FILE *f = fopen(path, "r");
    if (!f) return;
    size_t cap = 0, scap = 0;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == 'F') {
            char *tab = strchr(line, '\t'), *nl = strchr(line, '\n');
            if (!tab) continue;
            *tab = '\0';
            if (nl) *nl = '\0';
            if (g_map_n == cap) { cap = cap ? cap * 2 : 16; g_map = (MapFile *)realloc(g_map, cap * sizeof(MapFile)); }
            g_map[g_map_n++] = (MapFile){.made = lyn_strdup(line + 2), .src = lyn_strdup(tab + 1)};
            scap = 0;
            continue;
        }
        Seg s;
        int col;
        if (!g_map_n || sscanf(line, "%d %d %d %d", &s.line, &s.col, &s.src_line, &col) != 4) continue;
        MapFile *m = &g_map[g_map_n - 1];
        if (m->n == scap) { scap = scap ? scap * 2 : 64; m->segs = (Seg *)realloc(m->segs, scap * sizeof(Seg)); }
        m->segs[m->n++] = s;
    }
    fclose(f);
}

bool lyn_blood_place(const char *made, int line, int column, char *file, size_t cap, int *line_out) {
    if (!made) return false;
    for (size_t i = 0; i < g_map_n; i++) {
        const MapFile *m = &g_map[i];
        const char *base = strrchr(made, '/');
        if (strcmp(base ? base + 1 : made, m->made) != 0) continue;
        snprintf(file, cap, "%s/%s", g_root, m->src);
        *line_out = m->n ? 1 : line; /* a .blood file is as it was */
        for (size_t k = 0; k < m->n && (m->segs[k].line < line || (m->segs[k].line == line && m->segs[k].col <= column)); k++) *line_out = m->segs[k].src_line;
        return true;
    }
    return false;
}

/* Blood: the one that LYN_BLOOD names, or the one on the PATH */
static const char *blood_program(const LynApp *app) {
    const char *own = lyn_env_get(&app->env, "LYN_BLOOD", "");
    return *own ? own : "blood";
}
const char *lynb_blood_version(void) { return LYN_BLOOD_VERSION; }

static void add_problem(LynVal *errors, const char *file, int line, int col, const char *code, const char *message) {
    LynVal *e = lyn_obj();
    lyn_obj_set_str(e, "file", file);
    lyn_obj_set_int(e, "line", line);
    lyn_obj_set_int(e, "col", col);
    lyn_obj_set_str(e, "code", code);
    lyn_obj_set_str(e, "message", message);
    lyn_arr_push(errors, e);
}

/* "[check] rejected unbound_name: h (a.blood) at a.blood:4:3\n --> ..\n  hint: .." -> the place in the .lynb file, and the words */
static void blood_errors(const LynVal *list, const char *root, LynVal *errors) {
    size_t placed = 0; /* one mistake brings others in the files that Lyn made: they are only named when there is nothing else */
    for (size_t i = 0; i < lyn_arr_len(list); i++) {
        const char *d = lyn_as_str(lyn_arr_get(list, i), "");
        char *first = lyn_strndup(d, strcspn(d, "\n")), file[PATH_MAX] = "";
        char *at = NULL;
        for (char *p = first; (p = strstr(p, " at ")); p += 4) at = p;
        int line = 0, col = 1;
        if (at) {
            char *colon = strrchr(at, ':');
            /* "... at a.blood:4:3 (expr 6)" */
            char made[400] = "";
            const char *c = strstr(at, ".blood:");
            if (c) { snprintf(made, sizeof(made), "%.*s", (int)(c + 6 - at - 4), at + 4); sscanf(c + 7, "%d:%d", &line, &col); }
            (void)colon;
            int there = 0;
            if (*made && lyn_blood_place(made, line, col, file, sizeof(file), &there)) line = there;
            *at = '\0';
        }
        char *words = strstr(first, "rejected ");
        words = words ? words + 9 : first;
        char *open = strrchr(words, '('); /* "(a.blood)", "(app.ui.pages.f)": names of files and functions that nobody wrote */
        if (open && open > words && open[-1] == ' ' && !strchr(open, ' ')) open[-1] = '\0';
        LynBuf m;
        lynbuf_init(&m);
        lynbuf_appendf(&m, "%s", words);
        const char *hint = strstr(d, "hint: ");
        if (hint) lynbuf_appendf(&m, ". %.*s", (int)strcspn(hint + 6, "\n"), hint + 6);
        if (*file) placed++;
        else if (placed) { lynbuf_free(&m); free(first); continue; }
        else snprintf(file, sizeof(file), "%s", root);
        add_problem(errors, file, line > 0 ? line : 1, col, "BLOOD", m.data);
        lynbuf_free(&m);
        free(first);
    }
}

static bool put_file(const char *dir, const char *name, const char *text, size_t n) {
    char p[PATH_MAX + 300];
    size_t was = 0;
    snprintf(p, sizeof(p), "%s/%s", dir, name);
    char *old = lyn_read_file_alloc(p, &was);
    bool same = old && was == n && memcmp(old, text, n) == 0;
    free(old);
    return same || lyn_write_file_atomic(p, text, n, 0644);
}

/* What is in the folder but isn't of this app any more */
static void sweep(const char *dir, const LynVal *names) {
    DIR *dp = opendir(dir);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp))) {
        size_t n = strlen(de->d_name);
        if (n < 7 || strcmp(de->d_name + n - 6, ".blood") != 0 || lyn_obj_has(names, de->d_name)) continue;
        char p[PATH_MAX + 300];
        snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
        unlink(p);
    }
    closedir(dp);
}

static const char PACKAGE[] =
    "Package {\n    name: \"app\"\n    ffi: Ffi {\n        symbols: [\"lyn_*\"]\n        common: Link { c_sources: [\"bridge.c\"], c_flags: [\"-DLYN_APP\"] }\n    }\n}\n";

/* Two programs may serve the same project (lynb serve, and lynb check beside it): one at a time writes the folder and builds it */
static bool build_alone(LynApp *app, char *hash17, char *lib, size_t cap, size_t *made, LynVal *errors);
bool lyn_blood_build(LynApp *app, size_t n, char *hash17, char *lib, size_t cap, size_t *made, LynVal *errors) {
    (void)n;
    char p[PATH_MAX + 40];
    snprintf(p, sizeof(p), "%s/blood", app->paths->cache);
    lyn_mkdir_p(p);
    snprintf(p, sizeof(p), "%s/blood/lock", app->paths->cache);
    int fd = open(p, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (fd >= 0) while (flock(fd, LOCK_EX) != 0 && errno == EINTR) {}
    const bool ok = build_alone(app, hash17, lib, cap, made, errors);
    if (fd >= 0) close(fd);
    return ok;
}
static const char TEST_PACKAGE[] =
    "Package {\n    name: \"app\"\n    ffi: Ffi {\n        symbols: [\"lyn_*\", \"lynt_*\"]\n        common: Link { c_sources: [\"bridge.c\", \"tests.c\"], libs: [\"sqlite3\"] }\n    }\n}\n";
static bool g_testing;            /* lynb test: the tests are built, too, and run */
static const char *g_test_name;
static bool g_test_ok;
static bool run_tests(LynApp *app, const char *dir, LynVal *errors);

/* The app as Blood's compiler reads it: Lyn's part, and what was made of the files read last (g_made). all: everything that
 * the library depends on; map: which line of a file is which one of the source */
static bool write_folder(const char *dir, bool fast, LynBuf *all, LynBuf *map) {
    LynVal *names = lyn_obj();
    lynbuf_init(all);
    lynbuf_init(map);
    lynbuf_appendf(all, "%s %s %s\n", LYN_C_VERSION, LYN_BLOOD_VERSION, fast ? "dev" : "release");
    bool ok = g_testing ? put_file(dir, "package.blood", TEST_PACKAGE, sizeof(TEST_PACKAGE) - 1) : put_file(dir, "package.blood", PACKAGE, sizeof(PACKAGE) - 1);
    lyn_obj_set_bool(names, "package.blood", true);
    for (size_t i = 0; lyn_runtime_files[i].name; i++) {
        const LynRuntimeFile *f = &lyn_runtime_files[i];
        char name[200];
        if (strcmp(f->name, "sdk/bridge.c") == 0) snprintf(name, sizeof(name), "bridge.c");
        else if (strncmp(f->name, "sdk/lyn/", 8) == 0) snprintf(name, sizeof(name), "lyn__%s", f->name + 8);
        else if (g_testing && strncmp(f->name, "testing/", 8) == 0) snprintf(name, sizeof(name), "%s%s", strstr(f->name, ".blood") ? "lyn__" : "", f->name + 8);
        else continue;
        lynbuf_append(all, (const char *)f->data, f->len);
        lyn_obj_set_bool(names, name, true);
        ok = put_file(dir, name, (const char *)f->data, f->len) && ok;
    }
    for (size_t i = 0; i < lyn_arr_len(g_made); i++) {
        const LynVal *m = lyn_arr_get(g_made, i), *t = lyn_obj_get(m, "text");
        const char *name = lyn_obj_get_str(m, "name", ""), *src = lyn_obj_get_str(m, "src", "");
        if (g_testing ? strcmp(name, "main.blood") == 0 : lyn_obj_get_bool(m, "test", false)) continue;
        lynbuf_appendf(all, "\n%s\n", name);
        lynbuf_append(all, t->u.s.ptr, t->u.s.len);
        lyn_obj_set_bool(names, name, true);
        ok = put_file(dir, name, t->u.s.ptr, t->u.s.len) && ok;
        if (*src) lynbuf_appendf(map, "F %s\t%s\n%s", name, src, lyn_obj_get_str(m, "map", ""));
    }
    sweep(dir, names);
    lyn_free(names);
    return ok;
}

/* For editors: what Blood says about the files that lyn_compile_files read last, written into the folder `at` */
LynVal *lyn_blood_check(const char *root, const char *at, const char *blood, int (*run)(const char *dir, char *const argv[], LynBuf *out)) {
    char dir[PATH_MAX + 40], base[PATH_MAX + 40], path[PATH_MAX + 80];
    LynVal *errors = lyn_arr();
    LynBuf all, map, out;
    snprintf(dir, sizeof(dir), "%s/app", at);
    snprintf(base, sizeof(base), "%s/lib", at);
    snprintf(path, sizeof(path), "%s.map", base);
    if (!lyn_mkdir_p(dir) || !write_folder(dir, true, &all, &map)) return errors;
    lyn_write_file_atomic(path, map.data ? map.data : "", map.len, 0600);
    lynbuf_free(&all);
    lynbuf_free(&map);
    read_map(base, root);
    lynbuf_init(&out);
    char *argv[] = {(char *)blood, "--json", "check", NULL};
    if (run(dir, argv, &out) == 1) {
        const char *json = out.data ? strstr(out.data, "{\"") : NULL;
        LynVal *v = json ? lyn_json_parse(lyn_pstr(lyn_strndup(json, strcspn(json, "\n"))), NULL, 0) : NULL;
        blood_errors(lyn_obj_get(v, "diagnostics"), root, errors);
        lyn_free(v);
    }
    lynbuf_free(&out);
    return errors;
}

static bool build_alone(LynApp *app, char *hash17, char *lib, size_t cap, size_t *made, LynVal *errors) {
    const bool fast = !lyn_env_is_prod(&app->env);
    char dir[PATH_MAX + 40], tmp[PATH_MAX + 80];
    snprintf(dir, sizeof(dir), "%s/blood/%s", app->paths->cache, g_testing ? "test" : "app");
    if (!lyn_mkdir_p(dir)) { add_problem(errors, app->root_dir, 1, 1, "FILE", "The cache folder can't be written"); return false; }
    LynBuf all, map;
    bool ok = write_folder(dir, fast, &all, &map);
    char hex[65];
    lyn_sha256_hex((const uint8_t *)all.data, all.len, hex);
    lynbuf_free(&all);
    snprintf(hash17, 17, "%s", hex);
    snprintf(lib, cap, "%s/%s-%s.%s", app->paths->cache, g_testing ? "tests" : "app", hash17, LYN_LIB_END);
    char path[PATH_MAX + 80];
    snprintf(path, sizeof(path), "%s.map", lib);
    ok = lyn_write_file_atomic(path, map.data ? map.data : "", map.len, 0644) && ok;
    lynbuf_free(&map);
    if (!ok) { add_problem(errors, app->root_dir, 1, 1, "FILE", "The cache folder can't be written"); return false; }
    read_map(lib, app->root_dir);
    *made = 0;
    if (g_testing) { unlink(path); g_test_ok = run_tests(app, dir, errors); return false; } /* there is nothing to load */
    if (access(lib, F_OK) == 0) return true;
    snprintf(tmp, sizeof(tmp), "%s/new-%s-%d.%s", app->paths->cache, hash17, (int)getpid(), LYN_LIB_END);
    char *argv[] = {(char *)blood_program(app), "--json", "build", "app", "--emit", "cdylib", "-o", tmp, fast ? "--dev" : NULL, NULL};
    LynBuf out;
    lynbuf_init(&out);
    ok = run_in(dir, argv, &out);
    if (!ok && g_ended != 127 && (!out.data || !*out.data)) ok = run_in(dir, argv, &out); /* it ended without a word: once more */
    if (ok && rename(tmp, lib) != 0) ok = false;
    if (!ok) {
        unlink(tmp);
        const char *json = out.data ? strstr(out.data, "{\"") : NULL;
        LynVal *v = json ? lyn_json_parse(lyn_pstr(lyn_strndup(json, strcspn(json, "\n"))), NULL, 0) : NULL;
        size_t had = lyn_arr_len(errors);
        blood_errors(lyn_obj_get(v, "diagnostics"), app->root_dir, errors);
        lyn_free(v);
        if (lyn_arr_len(errors) == had) {
            char msg[900];
            if (g_ended != 127 && (!out.data || !*out.data)) snprintf(msg, sizeof(msg), "Blood ended (%d) without saying why", g_ended);
            else if (!out.data || !*out.data) snprintf(msg, sizeof(msg), "Blood wasn't found. Lyn needs exactly Blood " LYN_BLOOD_VERSION ": put it on the PATH, or name it in .env: LYN_BLOOD=/path/to/blood");
            else snprintf(msg, sizeof(msg), "Blood couldn't build the app: %.700s", out.data);
            add_problem(errors, app->root_dir, 1, 1, "BLOOD", msg);
        }
    } else *made = lyn_arr_len(g_made);
    lynbuf_free(&out);
    return ok;
}

/* What Blood says of tests that fail, without what is about Blood itself */
static char *without_noise(char *s) {
    LynBuf b;
    lynbuf_init(&b);
    for (char *l = s, *e; *l; l = e) {
        e = l + strcspn(l, "\n");
        if (*e) e++;
        const char *skip[] = {"backtrace:", "  #", "  rerun", "query-v2", "listed=", "\n", "  fail cases=", "ok listed="};
        bool noise = false;
        for (size_t i = 0; i < sizeof(skip) / sizeof(*skip); i++) if (strncmp(l, skip[i], strlen(skip[i])) == 0) noise = true;
        char line[2000];
        snprintf(line, sizeof(line), "%.*s", (int)(e - l), l);
        char *depth = strstr(line, " (depth ");
        if (depth) { if (strstr(depth, "unprepared")) noise = true; else snprintf(depth, 4, ":\n"); }
        for (char *h = line; (h = strchr(h, '#')); ) { size_t n = strspn(h + 1, "0123456789abcdef"); if (n >= 8) memmove(h, h + 1 + n, strlen(h + 1 + n) + 1); else h++; }
        if (!noise) lynbuf_append(&b, line, strlen(line));
    }
    return lynbuf_steal(&b);
}
/* The places in what Blood says, as places in the source */
static void print_places(const char *s) {
    const char *from = s;
    for (const char *p = s; (p = strstr(p, ".blood:")); p += 7) {
        const char *b = p;
        while (b > from && !strchr(" (\"'\n", b[-1])) b--;
        char made[400], at[PATH_MAX];
        int line = 0, l = atoi(p + 7);
        size_t n = strspn(p + 7, "0123456789");
        int col = p[7 + n] == ':' ? atoi(p + 8 + n) : 1;
        snprintf(made, sizeof(made), "%.*s", (int)(p + 6 - b), b);
        if (!n || !lyn_blood_place(made, l, col, at, sizeof(at), &line)) continue;
        printf("%.*s%s:%d", (int)(b - from), from, at, line);
        from = p + 7 + n;
        if (*from == ':' && from[1] >= '0' && from[1] <= '9') from += 1 + strspn(from + 1, "0123456789");
    }
    fputs(from, stdout);
}

static bool run_tests(LynApp *app, const char *dir, LynVal *errors) {
    char *argv[] = {(char *)blood_program(app), "test", "--show-output", g_test_name ? "-k" : NULL, (char *)g_test_name, NULL};
    LynBuf out;
    lynbuf_init(&out);
    setenv("LYN_MIGRATIONS", app->paths->migrations, 1);
    const bool ok = run_in(dir, argv, &out);
    const char *passed = out.data ? strstr(out.data, "passed=") : NULL;
    if (g_ended == 127) add_problem(errors, app->root_dir, 1, 1, "BLOOD", "Blood wasn't found. Lyn needs exactly Blood " LYN_BLOOD_VERSION);
    else {
        if (!ok && out.data && strstr(out.data, "no matching tests")) { puts("0 passed, 0 failed"); lynbuf_free(&out); return !g_test_name; }
        char *said = !ok && out.data ? without_noise(out.data) : NULL;
        if (said) print_places(said);
        free(said);
        const char *failed = out.data ? strstr(out.data, "failed=") : NULL, *refused = out.data ? strstr(out.data, "refused=") : NULL;
        printf("%d passed, %d failed\n", passed ? atoi(passed + 7) : 0, (failed ? atoi(failed + 7) : 0) + (refused ? atoi(refused + 8) : 0));
    }
    lynbuf_free(&out);
    return ok;
}
int lyn_blood_test(const char *dir, const char *only) {
    g_testing = true;
    g_test_name = only;
    LynVal *errors = NULL;
    lyn_app_build(dir, NULL, &errors);
    if (lyn_arr_len(errors)) lyn_print_errors(errors);
    lyn_free(errors);
    return g_test_ok ? 0 : 1;
}

void lyn_built_map(const char *lib, const char *root) { read_map(lib, root); }

/* ================= What `lynb build` keeps ================= */

/* Paths below the project are kept without its folder: "\x01/ui/pages/index.lynb" */
static void move_paths(LynVal *v, const char *from, const char *to) {
    if (!v) return;
    if (v->type == LYN_ARR) for (size_t i = 0; i < v->u.a.len; i++) {
        LynVal *x = v->u.a.items[i];
        const size_t n = strlen(from);
        if (x && x->type == LYN_STR && strncmp(x->u.s.ptr, from, n) == 0 && x->u.s.ptr[n] == '/') {
            LynBuf b;
            lynbuf_init(&b);
            lynbuf_appendf(&b, "%s%s", to, x->u.s.ptr + n);
            v->u.a.items[i] = lyn_str(b.data);
            lynbuf_free(&b);
            lyn_free(x);
        } else move_paths(x, from, to);
    }
    if (v->type == LYN_OBJ) for (size_t i = 0; i < v->u.o.len; i++) {
        LynVal *x = v->u.o.entries[i].val;
        const size_t n = strlen(from);
        if (x && x->type == LYN_STR && strncmp(x->u.s.ptr, from, n) == 0 && x->u.s.ptr[n] == '/') {
            LynBuf b;
            lynbuf_init(&b);
            lynbuf_appendf(&b, "%s%s", to, x->u.s.ptr + n);
            v->u.o.entries[i].val = lyn_str(b.data);
            lynbuf_free(&b);
            lyn_free(x);
        } else move_paths(x, from, to);
    }
}

bool lyn_built_write(const char *file, const char *root, LynCompileResult *const *files, const LynVal *paths, const char *hash, const char *lib_name) {
    LynVal *o = lyn_obj(), *list = lyn_arr();
    lyn_obj_set_str(o, "lynb", LYN_C_VERSION);
    lyn_obj_set_str(o, "hash", hash);
    lyn_obj_set_str(o, "library", lib_name);
    for (size_t i = 0; i < lyn_arr_len(paths); i++) {
        LynVal *f = lyn_obj();
        lyn_obj_set(f, "path", lyn_clone(lyn_arr_get(paths, i)));
        lyn_obj_set(f, "ast", lyn_clone(files[i]->ast));
        lyn_obj_set_str(f, "js", files[i]->js_src ? files[i]->js_src : "");
        lyn_arr_push(list, f);
    }
    move_paths(list, root, "\x01");
    lyn_obj_set(o, "files", list);
    char *js = lyn_json_stringify(o);
    bool ok = lyn_write_file_atomic(file, js, strlen(js), 0644);
    free(js);
    lyn_free(o);
    return ok;
}

LynCompileResult **lyn_built_read(const char *file, const char *root, LynVal *paths, char *hash17, char *lib, size_t cap, char *why, size_t why_cap) {
    size_t len = 0;
    char *raw = lyn_read_file_alloc(file, &len);
    LynVal *o = raw ? lyn_json_parse_ex(raw, len, 256u << 20, 400, why, why_cap) : NULL;
    free(raw);
    if (!o || o->type != LYN_OBJ) { lyn_free(o); return NULL; }
    if (strcmp(lyn_obj_get_str(o, "lynb", ""), LYN_C_VERSION) != 0) {
        snprintf(why, why_cap, "it was made by %s, this is " LYN_C_VERSION ": use the lynb in its folder, or build it again", lyn_obj_get_str(o, "lynb", "?"));
        lyn_free(o);
        return NULL;
    }
    LynVal *list = lyn_obj_get(o, "files");
    move_paths(list, "\x01", root);
    size_t n = lyn_arr_len(list);
    LynCompileResult **out = (LynCompileResult **)calloc(n + 1, sizeof(*out));
    for (size_t i = 0; i < n; i++) {
        LynVal *f = lyn_arr_get(list, i);
        lyn_arr_push(paths, lyn_clone(lyn_obj_get(f, "path")));
        out[i] = (LynCompileResult *)calloc(1, sizeof(LynCompileResult));
        out[i]->ast = lyn_clone(lyn_obj_get(f, "ast"));
        out[i]->errors = lyn_arr();
        out[i]->c_src = lyn_strdup("");
        out[i]->js_src = lyn_strdup(lyn_obj_get_str(f, "js", ""));
        out[i]->ok = true;
    }
    snprintf(hash17, 17, "%s", lyn_obj_get_str(o, "hash", ""));
    const char *sl = strrchr(file, '/');
    snprintf(lib, cap, "%.*s/%s", (int)(sl - file), file, lyn_obj_get_str(o, "library", ""));
    lyn_free(o);
    return out;
}
