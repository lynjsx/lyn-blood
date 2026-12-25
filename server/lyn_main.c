/* The command lync */
#define _POSIX_C_SOURCE 200809L
#include "lyn_core.h"
#include "lyn_project.h"
#include "lyn_serve.h"
#include "lyn_mesh.h"
#include "lyn_cron.h"
#include "lyn_crypto.h"
#include "lyn_compiler.h"
#include "lyn_devtools.h"
#include "lyn_lang.h"
#include "lyn_make.h"
#include "lyn_test.h"
#include "lyn_activity.h"

#include "lyn_blood.h"
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* What follows a command: opts are the options that it takes, with = when a value comes with one; most: how many other words */
typedef struct { const char *name, *args, *opts; int most; const char *what; } Command;
static const Command COMMANDS[] = {
    {"new", "<dir> [--minimal|--api|--saas]", "--default --minimal --api --saas --preset= --ext=", 1, "a new app; without an option it has sign-in and a dashboard. --ext=" LYN_EXT_SHORT_NAME ": its files end in " LYN_EXT_SHORT},
    {"serve", "[dir] [--port N] [--host A] [--split]", "--port= --host= --split --replicas= --service=", 1, "the server; changed files are on the page at once. --split: a process for each @service"},
    {"check", "[dir]", "", 1, "compiles everything and names every mistake"},
    {"test", "[dir] [--only=NAME]", "--only=", 1, "runs the test blocks of the app, each with a database of its own in memory"},
    {"build", "[dir] [--out DIR]", "--out=", 1, "makes a folder (dist) that runs on a server without Blood and without the source"},
    {"clear", "[dir]", "", 1, "deletes the cache folder (.lyn-cache), or what Lyn made in another one"},
    {"list", "[dir] [--json]", "--json", 1, "pages, endpoints and functions of an app"},
    {"compile", "<file" LYN_EXT ">", "", 1, "prints the Blood and the JavaScript made from a file"},
    {"migrate", "[dir]", "--back", 1, "runs what is in database/migrations (.sql) and hasn't run"},
    {"migrate:rollback", "[dir]", "", 1, "undoes the last batch (also: migrate --back)"},
    {"migrate:status", "[dir]", "", 1, "which have run"},
    {"make:page", "<name> [dir]", "", 2, "a new page: About, shop/PriceList, teas/[id]"},
    {"make:component", "<Name> [dir]", "", 2, "a new component"},
    {"make:migration", "<name> [dir]", "", 2, "a new migration: create_notes"},
    {"schedule:list", "[dir]", "", 1, "the functions with @schedule"},
    {"schedule:run", "[dir]", "", 1, "runs those that are due in this minute"},
    {"schedule:work", "[dir]", "", 1, "runs each task when it is due, until you stop it"},
    {"queue:work", "[dir] [--once]", "--once", 1, "does the jobs of the queue"},
    {"queue:stats", "[dir]", "", 1, "how many jobs wait, run, are done, failed"},
    {"queue:failed", "[dir]", "", 1, "the jobs that failed for good"},
    {"service:keygen", "[name]", "", 1, "keys for calls between services"},
    {"split:plan", "[dir] [--port N] [--replicas N]", "--port= --replicas=", 1, "the functions with @service, and how to start a process for each"},
    {"version", "", "", 0, "its version"},
    {"help", "", "", 0, "this list"},
    {NULL, NULL, NULL, 0, NULL}};


static void print_help(void) {
    printf("%s: pages, server functions and browser code in one .lynb (or .lblood) file, written in Blood\n\n", LYN_C_VERSION);
    for (const Command *c = COMMANDS; c->name; c++) {
        char how[80];
        snprintf(how, sizeof(how), "%s %s", c->name, c->args);
        printf("  " LYN_TOOL " %-46s %s\n", how, c->what);
    }
}

/* The words after the command: options and the others apart */
typedef struct { const Command *cmd; const char *word[64], *opt[64], *value[64]; int words, opts; } Args;

static const char *value_of(const Args *a, const char *name) { /* the last one counts */
    for (int i = a->opts - 1; i >= 0; i--) if (strcmp(a->opt[i], name) == 0) return a->value[i];
    return NULL;
}
static bool flag(const Args *a, const char *name) { return value_of(a, name) != NULL; }

/* Is this one of the options in opts? Then whether it takes a value */
static bool takes(const char *opts, const char *arg, size_t n, bool *value) {
    for (const char *p = opts; *p; p += strcspn(p, " "), p += *p == ' ') {
        size_t k = strcspn(p, " =");
        *value = p[k] == '=';
        if (k == n && strncmp(p, arg, n) == 0) return true;
    }
    return false;
}

/* false: something isn't known, and it was said */
static bool read_args(int argc, char **argv, Args *a) {
    static const char *const SHORT[][2] = {{"dev", "serve"}, {"--help", "help"}, {"-h", "help"}, {"--version", "version"}, {"-v", "version"}, {NULL, NULL}};
    const char *name = argc < 2 ? "help" : argv[1];
    memset(a, 0, sizeof(*a));
    for (int i = 0; SHORT[i][0]; i++) if (strcmp(SHORT[i][0], name) == 0) name = SHORT[i][1];
    for (const Command *c = COMMANDS; c->name && !a->cmd; c++) if (strcmp(c->name, name) == 0) a->cmd = c;
    if (!a->cmd) { fprintf(stderr, "Unknown command %s. See: " LYN_TOOL " help\n", name); return false; }
    for (int i = 2; a->cmd->opts && i < argc && i < 64; i++) {
        const char *arg = argv[i], *is = strchr(arg, '=');
        bool value = false;
        if (arg[0] != '-' || !arg[1]) {
            if (a->words < a->cmd->most) { a->word[a->words++] = arg; continue; }
        } else if (takes(a->cmd->opts, arg, is ? (size_t)(is - arg) : strlen(arg), &value) && (value ? is || i + 1 < argc : !is)) {
            char *plain = strndup(arg, is ? (size_t)(is - arg) : strlen(arg)); /* (until the program ends) */
            a->opt[a->opts] = plain;
            a->value[a->opts++] = !value ? "" : is ? is + 1 : argv[++i];
            continue;
        }
        fprintf(stderr, "%s doesn't know %s. Usage: " LYN_TOOL " %s %s (see " LYN_TOOL " help)\n", a->cmd->name, arg, a->cmd->name, a->cmd->args);
        return false;
    }
    return true;
}

/* The app that a command is for: the folder that was named (the at-th word) or this one, or the nearest above it with a
 * lyn.json; NULL: there is none, and it was said */
static const char *folder(const Args *a, int at) {
    static char dir[PATH_MAX];
    char why[2 * PATH_MAX + 200];
    if (lyn_find_app(a->words > at ? a->word[at] : ".", dir, sizeof(dir), why, sizeof(why))) return dir;
    fprintf(stderr, "%s\n", why);
    return NULL;
}

static int usage(const Args *a) { fprintf(stderr, "Usage: " LYN_TOOL " %s %s\n", a->cmd->name, a->cmd->args); return 1; }

static LynApp *open_app(const Args *a, int at) {
    LynVal *errors = NULL;
    const char *dir = folder(a, at);
    LynApp *app = dir ? lyn_app_load(dir, &errors) : NULL;
    if (!app) lyn_print_errors(errors);
    lyn_free(errors);
    return app;
}

static void print_json(LynVal *v) {
    char *js = lyn_json_stringify(v);
    puts(js);
    free(js);
    lyn_free(v);
}

/* --replicas, or 1; 0: that is no number for it, and it was said */
static int replicas(const Args *a) {
    const char *t = value_of(a, "--replicas");
    char *end = NULL;
    long n = t ? strtol(t, &end, 10) : 1;
    if (n >= 1 && n <= 32 && (!t || !*end)) return (int)n;
    fprintf(stderr, "--replicas is a number from 1 to 32\n");
    return 0;
}

static int serve(const Args *a) {
    const char *dir = folder(a, 0), *host = value_of(a, "--host"), *port = value_of(a, "--port");
    if (!dir) return 1;
    char *end = NULL;
    LynPaths *pp = malloc(sizeof(LynPaths));
    lyn_paths_resolve(dir, NULL, pp, false);
    long n = port ? strtol(port, &end, 10) : pp->port;
    free(pp);
    if ((port && (!*port || *end)) || n < 0 || n > 65535) { fprintf(stderr, "%s is not a port\n", port ? port : "\"port\" in lyn.json"); return 1; }
    if (value_of(a, "--service")) setenv("LYN_SERVICE", value_of(a, "--service"), 1);
    if (flag(a, "--split")) {
        char self[PATH_MAX];
        int each = replicas(a);
        if (!each || !lyn_own_path(self, sizeof(self)) || !lyn_mesh_split(self, dir, n ? (int)n : 8080, each)) return 1;
    }
    lyn_mesh_follow();
    return lyn_serve(dir, host ? host : "127.0.0.1", (int)n);
}

/* Who may use it, from the attributes: "everybody", "signed in", "role admin", "permission notes.write" */
static void who_may(const LynVal *anns, char *out, size_t cap) {
    const LynVal *a = lyn_obj_get(anns, "Auth"), *p = lyn_obj_get(anns, "Permission"), *r = lyn_obj_get(anns, "RateLimit");
    const LynVal *roles = lyn_obj_get(a, "_args");
    size_t n = 0;
    *out = '\0';
#define PUT(...) do { if (n < cap) n += (size_t)snprintf(out + n, cap - n, __VA_ARGS__); } while (0)
    if (p) PUT("permission %s", lyn_as_str(lyn_arr_get(lyn_obj_get(p, "_args"), 0), ""));
    if (a && lyn_arr_len(roles)) {
        PUT("%srole ", n ? ", " : "");
        for (size_t i = 0; i < lyn_arr_len(roles); i++) PUT("%s%s", i ? " or " : "", lyn_as_str(lyn_arr_get(roles, i), ""));
    } else if (a && !p) PUT("signed in");
    if (!n) PUT("everybody");
    if (r) PUT(", %lld in %lld s", (long long)lyn_as_int(lyn_arr_get(lyn_obj_get(r, "_args"), 0), 0), (long long)lyn_as_int(lyn_arr_get(lyn_obj_get(r, "_args"), 1), 60));
#undef PUT
}

static int list(const Args *a) {
    LynApp *app = open_app(a, 0);
    if (!app) return 1;
    char who[400];
    if (flag(a, "--json")) {
        LynVal *out = lyn_obj(), *rights = lyn_obj();
        lyn_obj_set(out, "routes", lyn_clone(app->routes));
        lyn_obj_set(out, "endpoints", lyn_clone(app->endpoints));
        lyn_obj_set(out, "rpc", lyn_clone(app->rpc));
        lyn_obj_set(out, "admin", lyn_clone(app->admin_items));
        lyn_obj_set(out, "services", lyn_clone(app->services));
        for (size_t i = 0; app->rpc && i < app->rpc->u.o.len; i++) {
            who_may(lyn_obj_get(lyn_obj_get(app->functions, lyn_as_str(app->rpc->u.o.entries[i].val, "")), "annotations"), who, sizeof(who));
            lyn_obj_set_str(rights, app->rpc->u.o.entries[i].key, who);
        }
        lyn_obj_set(out, "who", rights);
        print_json(out);
    } else {
        printf("Pages (%zu):\n", lyn_arr_len(app->routes));
        for (size_t i = 0; i < lyn_arr_len(app->routes); i++) {
            const LynVal *r = lyn_arr_get(app->routes, i);
            const char *comp = lyn_obj_get_str(r, "component", "");
            who_may(lyn_obj_get(lyn_obj_get(app->components, comp), "annotations"), who, sizeof(who));
            printf("  %-28s %-32s %s\n", lyn_obj_get_str(r, "path", "/"), comp, who);
        }
        printf("Endpoints (%zu):\n", lyn_arr_len(app->endpoints));
        for (size_t i = 0; i < lyn_arr_len(app->endpoints); i++) {
            const LynVal *e = lyn_arr_get(app->endpoints, i);
            who_may(lyn_obj_get(e, "annotations"), who, sizeof(who));
            printf("  %-6s %-21s %-32s %s\n", lyn_obj_get_str(e, "method", "GET"), lyn_obj_get_str(e, "path", "/"), lyn_obj_get_str(e, "fn", ""), who);
        }
        printf("Functions the browser calls (%zu):\n", app->rpc ? app->rpc->u.o.len : 0);
        for (size_t i = 0; app->rpc && i < app->rpc->u.o.len; i++) {
            who_may(lyn_obj_get(lyn_obj_get(app->functions, lyn_as_str(app->rpc->u.o.entries[i].val, "")), "annotations"), who, sizeof(who));
            printf("  %-61s %s\n", app->rpc->u.o.entries[i].key, who);
        }
        printf("Admin views (%zu):\n", lyn_arr_len(app->admin_items));
        for (size_t i = 0; i < lyn_arr_len(app->admin_items); i++) {
            const LynVal *v = lyn_arr_get(app->admin_items, i);
            printf("  %s: %s (%s)\n", lyn_obj_get_str(v, "group", ""), lyn_obj_get_str(v, "label", ""), lyn_obj_get_str(v, "renderer", ""));
        }
    }
    lyn_app_free(app);
    return 0;
}

static int build(const Args *a) {
    const char *dir = folder(a, 0), *out = value_of(a, "--out");
    if (!dir) return 1;
    char to[PATH_MAX], mark[PATH_MAX + 32];
    if (out && *out) snprintf(to, sizeof(to), "%s", out); else snprintf(to, sizeof(to), "%s/dist", dir);
    /* only a folder that build made itself is made anew; what else is in it (.env, storage/, the database) stays */
    snprintf(mark, sizeof(mark), "%s/" LYN_BUILT, to);
    if (access(to, F_OK) == 0 && access(mark, F_OK) != 0 && rmdir(to) != 0) { fprintf(stderr, "%s is already there, and " LYN_TOOL " build didn't make it. Another place: --out=<folder>\n", to); return 1; }
    LynVal *errors = NULL;
    bool ok = lyn_app_build(dir, to, &errors);
    if (!ok) lyn_print_errors(errors);
    lyn_free(errors);
    if (!ok) return 1;
    printf("Made %s: the program, the compiled app, public/ and the migrations. No source and no .env is in it.\n"
           "There: write a .env with APP_KEY=..., then ./" LYN_TOOL " migrate and ./" LYN_TOOL " serve --port 8080\n", to);
    return 0;
}

/* One component of the kit; there: what to give when the app has it already */
static int add_one(const LynPaths *pp, const char *name, int there) {
    char *code = lyn_uikit_scaffold(name), out[PATH_MAX];
    int rc = 1;
    if (!code) fprintf(stderr, "The kit has no %s. See: " LYN_TOOL " ui:list\n", name);
    else if (!lyn_source_target(pp->components, name, pp->ext, out, sizeof(out))) fprintf(stderr, "The path is too long\n");
    else if (access(out, F_OK) == 0) { fprintf(there ? stderr : stdout, "%s is already there\n", out); rc = there; }
    else if (!lyn_write_file_atomic(out, code, strlen(code), 0644)) fprintf(stderr, "%s can't be written\n", out);
    else { printf("Added %s\n", out); rc = 0; }
    free(code);
    return rc;
}

static int ui_add(const Args *a) {
    bool all = flag(a, "--all");
    if (!all && !a->words) return usage(a);
    if (all && a->words > 1) return usage(a);
    const char *dir = folder(a, all ? 0 : 1);
    if (!dir) return 1;
    int rc = 0;
    LynPaths *pp = malloc(sizeof(LynPaths));
    lyn_paths_resolve(dir, NULL, pp, true);
    if (!all) rc = add_one(pp, a->word[0], 1);
    else {
        LynVal *kit = lyn_uikit_catalog();
        for (size_t i = 0; i < lyn_arr_len(kit) && !rc; i++) rc = add_one(pp, lyn_obj_get_str(lyn_arr_get(kit, i), "name", ""), 0);
        lyn_free(kit);
    }
    free(pp);
    return rc;
}

static int migrate(const Args *a) {
    bool back = flag(a, "--back") || strcmp(a->cmd->name, "migrate:rollback") == 0, look = strcmp(a->cmd->name, "migrate:status") == 0;
    LynApp *app = open_app(a, 0);
    if (!app) return 1;
    const char *dir = app->paths->migrations;
    int rc = 0;
    if (lyn_db_in_memory(app->db)) {
        fprintf(stderr, "This app keeps its database in memory, so there is nothing to migrate. Name a file in lyn.json: \"database\": \"database/app.sqlite\"\n");
        rc = 1;
    } else if (look) {
        LynVal *all = lyn_migrate_dir_status(app->db, dir);
        for (size_t i = 0; i < lyn_arr_len(all); i++) {
            const LynVal *m = lyn_arr_get(all, i);
            printf("%-8s %s\n", lyn_obj_get_str(m, "status", ""), lyn_obj_get_str(m, "migration", ""));
        }
        if (!lyn_arr_len(all)) puts("No migrations");
        lyn_free(all);
    } else {
        LynVal *done = lyn_migrate_dir(app->db, dir, back);
        if (!done) fprintf(stderr, lyn_db_kind(app->db) == LYN_MYSQL ? "It stopped, and what ran before stays, since MySQL takes back no change of a table: %s\n" : "Nothing was changed: %s\n", app->db->last_err);
        for (size_t i = 0; i < lyn_arr_len(done); i++) printf("%s %s\n", back ? "undone" : "done  ", lyn_as_str(lyn_arr_get(done, i), ""));
        if (done && !lyn_arr_len(done)) puts(back ? "Nothing to undo" : "Nothing to do");
        rc = done ? 0 : 1;
        lyn_free(done);
    }
    lyn_app_free(app);
    return rc;
}

static int new_app(const Args *a) {
    static const char *const PRESETS[] = {"--default", "--minimal", "--api", "--saas", NULL};
    char err[PATH_MAX + 300];
    const char *preset = value_of(a, "--preset"), *dir = a->word[0];
    int said = preset != NULL;
    for (int i = 0; PRESETS[i]; i++) if (flag(a, PRESETS[i])) { preset = PRESETS[i] + 2; said++; }
    if (!dir || said > 1) return usage(a);
    if (!lyn_app_scaffold_new(dir, preset, value_of(a, "--ext"), err, sizeof(err))) { fprintf(stderr, "%s\n", err); return 1; }
    bool accounts = !preset || strcmp(preset, "default") == 0 || strcmp(preset, "saas") == 0, api = preset && strcmp(preset, "api") == 0;
    char *tool = lyn_command_name(), *to = lyn_shell_quote(dir);
    printf("Made a new app in %s. Next:\n\n", dir);
    if (strcmp(dir, ".") != 0) printf("  cd %s\n", to);
    if (accounts) printf("  %s migrate\n", tool);
    printf("  %s serve\n\nThen open http://127.0.0.1:8080%s%s\nStudio, the developer's tools: http://127.0.0.1:8080/_lyn/studio\n", tool, api ? "/api/ping" : "/", accounts ? " and sign up at http://127.0.0.1:8080/register" : "");
    free(tool);
    free(to);
    return 0;
}

static int make(const Args *a) {
    if (!a->words) return usage(a);
    const char *what = a->cmd->name + 5, *dir = folder(a, 1);
    if (!dir) return 1;
    LynPaths *pp = malloc(sizeof(LynPaths));
    lyn_paths_resolve(dir, NULL, pp, true);
    char out[PATH_MAX], why[PATH_MAX + 300];
    bool ok = strcmp(what, "page") == 0 ? lyn_make_page(pp, a->word[0], out, sizeof(out), why, sizeof(why))
            : strcmp(what, "component") == 0 ? lyn_make_component(pp, a->word[0], out, sizeof(out), why, sizeof(why))
            : lyn_make_migration(pp, a->word[0], out, sizeof(out), why, sizeof(why));
    if (!ok) fprintf(stderr, "%s\n", why); else printf("Made %s\n", lyn_paths_rel(pp, out));
    char *tool = lyn_command_name();
    if (ok && strcmp(what, "migration") == 0) printf("Write what it does, then run it: %s migrate\n", tool);
    free(tool);
    free(pp);
    return ok ? 0 : 1;
}

static bool has_page(const LynApp *app, const char *path) {
    for (size_t i = 0; i < lyn_arr_len(app->routes); i++) if (strcmp(lyn_obj_get_str(lyn_arr_get(app->routes, i), "path", ""), path) == 0) return true;
    return false;
}

static int make_crud(const Args *a) {
    LynBuf fields;
    lynbuf_init(&fields);
    lynbuf_puts(&fields, flag(a, "--fields") ? value_of(a, "--fields") : "");
    Args rest = *a; /* the words without the fields: the model and the folder */
    rest.words = 0;
    for (int i = 0; i < a->words; i++) {
        if (i && strchr(a->word[i], ':')) lynbuf_appendf(&fields, "%s%s", fields.len ? "," : "", a->word[i]);
        else if (rest.words < 2) rest.word[rest.words++] = a->word[i];
        else { lynbuf_free(&fields); return usage(a); }
    }
    if (!rest.words || (flag(a, "--auth") && flag(a, "--public"))) { lynbuf_free(&fields); return usage(a); }
    LynApp *app = open_app(&rest, 1);
    if (!app) { lynbuf_free(&fields); return 1; }
    LynVal *b = lyn_obj();
    lyn_obj_set_str(b, "model", rest.word[0]);
    lyn_obj_set_str(b, "fields", fields.data);
    lyn_obj_set_bool(b, "virtual", flag(a, "--virtual"));
    lyn_obj_set_bool(b, "force", flag(a, "--force"));
    lyn_obj_set_bool(b, "auth", !flag(a, "--public"));
    lyn_obj_set_bool(b, "public", flag(a, "--public"));
    lyn_obj_set_bool(b, "cli", true);
    LynVal *made = lyn_make_crud(app, b);
    bool ok = lyn_obj_get_bool(made, "ok", false);
    if (!ok) fprintf(stderr, "%s\n", lyn_obj_get_str(made, "error", "The page can't be made"));
    else {
        const char *who = lyn_obj_get_str(made, "access", ""), *route = lyn_obj_get_str(made, "route", ""), *mig = lyn_obj_get_str(made, "migration", "");
        int port = app->paths->port;
        char *tool = lyn_command_name();
        printf("Made %s%s%s\n\nNext:\n\n", lyn_obj_get_str(made, "path", ""), *mig ? " and " : "", mig);
        if (*mig) printf("  %s migrate\n", tool);
        printf("  %s serve\n\nand open http://127.0.0.1:%d%s\n", tool, port, route);
        if (*who == 'p') puts("Everybody may open it, add rows and delete them (--public).");
        else {
            bool admin = strcmp(who, "admin") == 0;
            printf("%s may open it, add rows and delete them. --public opens it to everybody.\n", admin ? "It shows the accounts, so only one with the role admin" : "Who is signed in");
            if (!has_page(app, "/login")) puts("This app has no page /login, so nobody can sign in yet. docs/auth.md shows how to add it, or make this page again with --public --force.");
            else if (has_page(app, "/register")) printf("Sign up at http://127.0.0.1:%d/register\n", port);
            else printf("Sign in at http://127.0.0.1:%d/login\n", port);
            if (admin) printf("Then give yourself the role, in Studio's Database tab (http://127.0.0.1:%d/_lyn/studio) with \"Allow write queries\":\n  UPDATE %s SET role = 'admin' WHERE email = 'you@example.com'\n", port, lyn_obj_get_str(made, "table", ""));
        }
        free(tool);
    }
    lyn_free(made);
    lyn_free(b);
    lyn_app_free(app);
    lynbuf_free(&fields);
    return ok ? 0 : 1;
}

static int failed_jobs(LynApp *app) {
    if (lyn_db_in_memory(app->db)) { fprintf(stderr, "This app keeps its database in memory, so no other process can see its jobs\n"); return 1; }
    LynVal *all = lyn_db_query(app->db, "SELECT id, type, attempts, CASE WHEN failure <> '' THEN failure ELSE last_error END AS why FROM lyn_jobs WHERE status = 'dead' ORDER BY id DESC LIMIT 200", NULL);
    for (size_t i = 0; i < lyn_arr_len(all); i++) {
        const LynVal *j = lyn_arr_get(all, i);
        char *why = lyn_mask_message(&app->env, lyn_obj_get_str(j, "why", "")); /* (it may name a secret) */
        printf("  %-6lld %-28s %lld times  %s\n", (long long)lyn_obj_get_int(j, "id", 0), lyn_obj_get_str(j, "type", ""), (long long)lyn_obj_get_int(j, "attempts", 0), why);
        free(why);
    }
    if (!lyn_arr_len(all)) puts("No failed jobs");
    lyn_free(all);
    return 0;
}

int lynb_main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN); /* a mail server or Redis that hangs up is an error of that call, not the end of the program */
    if (argc == 3 && strcmp(argv[1], "studio:demo") == 0) return lyn_studio_print_demo(argv[2]); /* for Studio only */
    if (argc == 5 && strcmp(argv[1], "schedule:run") == 0 && strcmp(argv[4], "--studio") == 0) return lyn_schedule_run(argv[3], argv[2], 3); /* the same */
    if (argc == 5 && strcmp(argv[1], "test") == 0 && strcmp(argv[3], "--one") == 0) return lyn_test_one(argv[2], (size_t)strtoul(argv[4], NULL, 10), 3); /* for `lynb test` */
    Args given, *a = &given;
    if (!read_args(argc, argv, a)) return 1;
    const char *cmd = a->cmd->name;
    if (strcmp(cmd, "help") == 0) { print_help(); return 0; }
    if (strcmp(cmd, "version") == 0) { puts(LYN_C_VERSION); return 0; }
    if (strcmp(cmd, "new") == 0) return new_app(a);
    if (strcmp(cmd, "serve") == 0) return serve(a);
    if (strcmp(cmd, "list") == 0) return list(a);
    if (strcmp(cmd, "ui:add") == 0) return ui_add(a);
    if (strncmp(cmd, "migrate", 7) == 0) return migrate(a);
    if (strcmp(cmd, "make:crud") == 0) return make_crud(a);
    if (strncmp(cmd, "make:", 5) == 0) return make(a);
    if (strcmp(cmd, "compile") == 0) {
        if (!a->words) return usage(a);
        LynCompileResult *cr = lyn_compile_file(a->word[0]);
        bool ok = cr->ok;
        if (ok) printf("/* ========== Blood ========== */\n%s\n/* ========== JavaScript ========== */\n%s\n", cr->c_src ? cr->c_src : "", cr->js_src && *cr->js_src ? cr->js_src : "// none: nothing here follows state");
        else lyn_print_errors(cr->errors);
        lyn_compile_free(cr);
        return ok ? 0 : 1;
    }
    if (strcmp(cmd, "ui:list") == 0) {
        LynVal *cat = lyn_uikit_catalog();
        for (size_t i = 0; i < lyn_arr_len(cat); i++) printf("  %-12s %s\n", lyn_obj_get_str(lyn_arr_get(cat, i), "name", ""), lyn_obj_get_str(lyn_arr_get(cat, i), "description", ""));
        lyn_free(cat);
        return 0;
    }
    if (strcmp(cmd, "service:keygen") == 0) {
        uint8_t pk[32], sk[64];
        lyn_ed25519_keygen(pk, sk);
        char *pub = lyn_b64_encode(pk, 32, true), *sec = lyn_b64_encode(sk, 64, true), *hmac = lyn_random_hex(32);
        printf("ED25519_PUBLIC_KEY=%s\nED25519_SECRET_KEY=%s\nSERVICE_HMAC_SECRET=%s\n", pub, sec, hmac);
        free(pub); free(sec);
        pub = lyn_b64_encode(pk, 32, false); sec = lyn_b64_encode(sk, 64, false);
        const char *name = a->words ? a->word[0] : "gateway";
        printf("\n# Processes that call each other share this one:\nINTERNAL_SERVICE_KEY=%s\n# or each has a key of its own. For %s only:\nLYN_SERVICE_SIGNING_KEY=%s\n# for each one that it calls:\nLYN_SERVICE_PUBLIC_KEYS=%s:%s\n", hmac, name, sec, name, pub);
        free(pub); free(sec); free(hmac);
        return 0;
    }
    if (strcmp(cmd, "clear") == 0) {
        const char *dir = a->words ? a->word[0] : ".";
        char why[3 * PATH_MAX];
        if (!lyn_app_clear(dir, why, sizeof(why))) { fprintf(stderr, "%s\n", why); return 1; }
        return 0;
    }
    const char *dir = folder(a, 0);
    if (!dir) return 1;
    if (strcmp(cmd, "queue:work") == 0) return lyn_queue_work(dir, flag(a, "--once"));
    if (strcmp(cmd, "schedule:run") == 0) return lyn_schedule_run_due(dir);
    if (strcmp(cmd, "schedule:work") == 0) return lyn_schedule_work(dir);
    if (strcmp(cmd, "test") == 0) return lyn_blood_test(dir, value_of(a, "--only"));
    if (strcmp(cmd, "build") == 0) return build(a);
    if (strcmp(cmd, "check") == 0) {
        LynVal *errors = NULL;
        bool ok = lyn_app_build(dir, NULL, &errors);
        if (ok) printf("OK: %s\n", dir); else lyn_print_errors(errors);
        lyn_free(errors);
        return ok ? 0 : 1;
    }
    LynApp *app = open_app(a, 0);
    if (!app) return 1;
    int rc = 0;
    if (strcmp(cmd, "queue:stats") == 0) print_json(lyn_queue_stats(&app->queue));
    else if (strcmp(cmd, "queue:failed") == 0) rc = failed_jobs(app);
    else {
        bool plan = strcmp(cmd, "split:plan") == 0;
        LynVal *l = plan ? lyn_clone(app->services) : lyn_schedule_list(&app->schedule);
        for (size_t i = 0; i < lyn_arr_len(l); i++) {
            const LynVal *t = lyn_arr_get(l, i);
            if (plan) printf("  %-12s %-32s %s\n", lyn_obj_get_str(t, "service", ""), lyn_obj_get_str(t, "fn", ""), lyn_obj_get_str(t, "file", ""));
            else printf("  %-32s %s%s\n", lyn_obj_get_str(t, "name", ""), lyn_obj_get_str(t, "cron", ""), lyn_cron_valid(lyn_obj_get_str(t, "cron", "")) ? "" : "   (isn't a time: it doesn't run)");
        }
        if (!lyn_arr_len(l)) puts(plan ? "No functions with @service" : "No scheduled tasks");
        else if (plan) {
            const char *port = value_of(a, "--port");
            int p = port ? atoi(port) : app->paths->port, each = replicas(a);
            if (p < 1 || p > 65535 || !each) rc = 1; else lyn_mesh_plan(app, p, each);
        }
        lyn_free(l);
    }
    lyn_app_free(app);
    return rc;
}
