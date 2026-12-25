#define _POSIX_C_SOURCE 200809L
#include "lyn_stop.h"

#include "lyn_batteries.h"
#include "lyn_core.h"
#include "lyn_db.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static struct { pthread_mutex_t mu; int64_t id; char lease[64], what[160]; } at = {.mu = PTHREAD_MUTEX_INITIALIZER};

void lyn_stop_job(int64_t id, const char *lease, const char *what) {
    pthread_mutex_lock(&at.mu);
    at.id = id;
    snprintf(at.lease, sizeof(at.lease), "%s", lease ? lease : "");
    snprintf(at.what, sizeof(at.what), "%s", what ? what : "");
    pthread_mutex_unlock(&at.mu);
}

typedef struct { const volatile sig_atomic_t *stop, *code; char *path, *url; int64_t most_s; } Watch;

/* A connection of its own: the app's is in the hands of the code that doesn't end. While that has the database locked, the lease
 * says when the job is tried again. */
static bool give_back(const Watch *w) {
    char why[300];
    struct stat st;
    LynDb *db = *w->url ? lyn_db_open_url(w->url, why, sizeof(why)) : *w->path && stat(w->path, &st) == 0 ? lyn_db_open(w->path) : NULL;
    if (!db) return false;
    int64_t now = (int64_t)time(NULL);
    LynVal *a = lyn_arr();
    db->quiet = true;
    lyn_arr_push(a, lyn_int(now));
    lyn_arr_push(a, lyn_int(now));
    lyn_arr_push(a, lyn_int(at.id));
    lyn_arr_push(a, lyn_str(at.lease));
    bool ok = lyn_db_exec(db, "UPDATE lyn_jobs SET last_error=CASE WHEN attempts>=max_attempts THEN 'the worker stopped before the job was done' ELSE last_error END, "
                              "status=CASE WHEN attempts>=max_attempts THEN 'dead' ELSE 'pending' END, lease='', lease_until=0, available_at=?, updated_at=? "
                              "WHERE id=? AND lease=? AND status='running'", a) == 1;
    lyn_free(a);
    lyn_db_close(db);
    return ok;
}

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void *watch(void *arg) {
    const Watch *w = (const Watch *)arg;
    const struct timespec nap = {0, 100 * 1000000L};
    while (!__atomic_load_n(w->stop, __ATOMIC_ACQUIRE)) nanosleep(&nap, NULL);
    int64_t since = now_ms(), idle = since; /* idle: since when no job runs any more. What is left to do then has its own time */
    for (;; nanosleep(&nap, NULL)) {
        pthread_mutex_lock(&at.mu);
        if (at.id) idle = now_ms();
        int64_t gone = now_ms() - (at.id ? since : idle);
        if (gone < (at.id ? w->most_s : LYN_STOP_REQUEST) * 1000) { pthread_mutex_unlock(&at.mu); continue; }
        /* (the lock is kept: a job that ends just now isn't given back as well) */
        if (!at.id) fprintf(stderr, "[lyn] Told to stop %lld seconds ago, and a request still runs: the process ends without it\n", (long long)gone / 1000);
        else fprintf(stderr, "[lyn] Told to stop %lld seconds ago (LYN_STOP_SECONDS), and %s still runs: the process ends without it%s\n", (long long)gone / 1000, at.what,
                     at.id < 0 ? "" : give_back(w) ? ". It is in the queue again" : ". The queue tries it again once its lease is over");
#ifdef LYN_COUNTED
        LYN_COUNTED(); /* (the tests' count of the lines that ran) */
#endif
        _exit(__atomic_load_n(w->code, __ATOMIC_RELAXED));
    }
    return NULL;
}

void lyn_stop_watch(LynApp *app, const volatile sig_atomic_t *stop, const volatile sig_atomic_t *code) {
    static bool there;
    if (there || !app) return;
    Watch *w = (Watch *)malloc(sizeof(Watch));
    const char *set = lyn_env_get(&app->env, "LYN_STOP_SECONDS", "");
    char *end;
    long s = strtol(set, &end, 10);
    if (*set && (*end || s < 1 || s > 86400)) { fprintf(stderr, "[lyn] LYN_STOP_SECONDS is \"%.40s\", and has to be a number of seconds from 1 to 86400: 60 counts\n", set); s = 0; }
    *w = (Watch){stop, code, lyn_strdup(lyn_db_in_memory(app->db) || app->db->remote ? "" : app->db->path), lyn_strdup(app->db && app->db->remote ? lyn_env_get(&app->env, "DATABASE_URL", "") : ""), s > 0 ? s : 60};
    pthread_t t;
    if (pthread_create(&t, NULL, watch, w) == 0) { pthread_detach(t); there = true; }
    else { free(w->path); free(w->url); free(w); }
}
