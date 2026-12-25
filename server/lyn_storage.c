/* storage_put and the others: the folder storage/, or a store that speaks S3 (STORAGE_DRIVER) */
#define _POSIX_C_SOURCE 200809L
#include "lyn_project.h"
#include "lyn_runtime.h"
#include "lyn_s3.h"

#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct { LynApp *app; bool s3; LynS3 s; } Store;

/* false: there is no app, or the settings of S3 aren't whole. Then nothing falls back to the folder */
static bool store(Store *t) {
    LynReqCtx *rc = lyn_cur_rc();
    t->app = rc ? rc->app : NULL;
    if (!t->app) return false;
    const char *driver = lyn_env_get(&t->app->env, "STORAGE_DRIVER", "local");
    char why[200];
    t->s3 = !lyn_app_testing && strcmp(driver, "local") != 0;
    if (!t->s3) return true;
    if (strcmp(driver, "s3") != 0) snprintf(why, sizeof(why), "STORAGE_DRIVER is local or s3, not \"%.40s\"", driver);
    else if (lyn_s3_settings(&t->app->env, &t->s, why, sizeof(why))) return true;
    fprintf(stderr, "[lyn] storage: %s\n", why);
    return false;
}

/* A status of S3; the log hears of what isn't 200 or 404 */
static int s3(const Store *t, const char *method, const char *path, const char *type, const void *data, size_t n, char **out, size_t *len) {
    char why[500] = "";
    int st = lyn_s3_call(&t->s, method, path, NULL, type, data, n, out, len, why, sizeof(why));
    if ((st < 200 || st > 299) && st != 404) fprintf(stderr, "[lyn] storage: %s %.200s: %s\n", method, path ? path : "", why);
    return st;
}

bool storage_put(const char *path, const void *data, size_t len) {
    Store t;
    if (!store(&t)) return false;
    if (!t.s3) return lyn_disk_put(&t.app->disk, path, data, len);
    int st = s3(&t, "PUT", path, lyn_sniff_mime((const uint8_t *)data, len, path), data ? data : "", len, NULL, NULL);
    return st >= 200 && st <= 299;
}

char *storage_get(const char *path, size_t *len) {
    Store t;
    size_t n = 0;
    char *out = NULL;
    if (store(&t)) { if (t.s3) s3(&t, "GET", path, NULL, NULL, 0, &out, &n); else out = lyn_disk_get(&t.app->disk, path, &n); }
    if (len) *len = out ? n : 0;
    return lyn_pstr(out);
}

bool storage_del(const char *path) {
    Store t;
    if (!store(&t)) return false;
    if (!t.s3) return lyn_disk_delete(&t.app->disk, path);
    int st = s3(&t, "DELETE", path, NULL, NULL, 0, NULL, NULL);
    return st >= 200 && st <= 299;
}

int64_t storage_size(const char *path) {
    Store t;
    if (!store(&t)) return -1;
    if (t.s3) { size_t n = 0; int st = s3(&t, "HEAD", path, NULL, NULL, 0, NULL, &n); return st >= 200 && st <= 299 ? (int64_t)n : -1; }
    char full[PATH_MAX];
    struct stat st;
    return lyn_disk_resolve_safe(&t.app->disk, path, full, sizeof(full)) && stat(full, &st) == 0 && S_ISREG(st.st_mode) ? (int64_t)st.st_size : -1;
}
bool storage_exists(const char *path) { return storage_size(path) >= 0; }

const char *storage_url(const char *path, int seconds) {
    Store t;
    if (!store(&t)) return "";
    char *u = t.s3 ? lyn_s3_link(&t.s, "GET", path, seconds, 0) : lyn_disk_signed_url(&t.app->disk, path, seconds);
    return u ? lyn_pstr(u) : "";
}

const char *storage_public_url(const char *path) {
    Store t;
    char *u = store(&t) && t.s3 ? lyn_s3_url(&t.s, path) : NULL;
    return u ? lyn_pstr(u) : "";
}

const char *storage_upload_url(const char *path, int seconds) {
    Store t;
    char *u = store(&t) && t.s3 ? lyn_s3_link(&t.s, "PUT", path, seconds, 0) : NULL;
    return u ? lyn_pstr(u) : "";
}

static void walk(const char *root, const char *below, const char *prefix, LynVal *out, int deep) {
    char dir[PATH_MAX];
    if (deep > 32 || snprintf(dir, sizeof(dir), "%s%s%s", root, *below ? "/" : "", below) >= (int)sizeof(dir)) return;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
        char full[PATH_MAX], name[PATH_MAX];
        struct stat st;
        if (e->d_name[0] == '.' || snprintf(full, sizeof(full), "%s/%s", dir, e->d_name) >= (int)sizeof(full) || snprintf(name, sizeof(name), "%s%s%s", below, *below ? "/" : "", e->d_name) >= (int)sizeof(name)) continue;
        if (lstat(full, &st) != 0) continue; /* a link counts as nothing: it may lead out of the folder */
        if (S_ISDIR(st.st_mode)) walk(root, name, prefix, out, deep + 1);
        else if (S_ISREG(st.st_mode) && strncmp(name, prefix, strlen(prefix)) == 0) lyn_arr_push(out, lyn_str(name));
    }
    if (d) closedir(d);
}

static int by_name(const void *a, const void *b) { return strcmp(lyn_as_str(*(LynVal *const *)a, ""), lyn_as_str(*(LynVal *const *)b, "")); }

LynVal *storage_list(const char *prefix) {
    Store t;
    if (!store(&t)) return lyn_p(lyn_arr());
    if (t.s3) {
        char why[500];
        LynVal *all = lyn_s3_list(&t.s, prefix, why, sizeof(why));
        if (!all) fprintf(stderr, "[lyn] storage: %s\n", why);
        return lyn_p(all ? all : lyn_arr());
    }
    LynVal *out = lyn_arr();
    walk(t.app->disk.root_dir, "", prefix ? prefix : "", out, 0);
    if (lyn_arr_len(out)) qsort(out->u.a.items, lyn_arr_len(out), sizeof(LynVal *), by_name);
    return lyn_p(out);
}
