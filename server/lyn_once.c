#define _POSIX_C_SOURCE 200809L
#include "lyn_once.h"
#include "lyn_remote.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* This process on this machine: in a container every process is number 1, so its machine's name belongs to it */
static void who(char out[160]) {
    char host[100] = "";
    if (gethostname(host, sizeof(host) - 1) != 0 || !*host) snprintf(host, sizeof(host), "?");
    snprintf(out, 160, "%s:%ld", host, (long)getpid());
}

static bool gone(const char *owner) { /* a process of this machine that isn't there any more */
    char me[160];
    who(me);
    const char *a = strrchr(owner, ':'), *b = strrchr(me, ':');
    if (!a || !b || a - owner != b - me || strncmp(owner, me, (size_t)(a - owner)) != 0) return false;
    long pid = strtol(a + 1, NULL, 10);
    return pid > 0 && pid != (long)getpid() && kill((pid_t)pid, 0) != 0 && errno == ESRCH;
}

static LynVal *list(const char *text, int64_t a, int64_t b, const char *more) {
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_str(text));
    if (a >= 0) lyn_arr_push(p, lyn_int(a));
    if (b >= 0) lyn_arr_push(p, lyn_int(b));
    if (more) lyn_arr_push(p, lyn_str(more));
    return p;
}

static bool make_table(LynDb *db) {
    return lyn_own_script(db, "CREATE TABLE IF NOT EXISTS lyn_schedule (task VARCHAR(190) NOT NULL PRIMARY KEY, last_minute BIGINT NOT NULL, busy_until BIGINT NOT NULL, owner VARCHAR(190) NOT NULL)");
}

bool lyn_once_claim(LynDb *db, const char *task, int64_t now, bool *held) {
    *held = false;
    if (lyn_db_in_memory(db)) return true;
    int64_t minute = now / 60;
    char me[160];
    who(me);
    for (int round = 0, failed = 0; round < 200 && failed < 10; round++) {
        LynVal *p = list(task, -1, -1, NULL);
        LynVal *rows = lyn_db_has_table(db, "lyn_schedule") || make_table(db) ? lyn_db_try(db, "SELECT last_minute, busy_until, owner FROM lyn_schedule WHERE task = ?", p) : NULL;
        lyn_free(p);
        if (!rows) break;
        const LynVal *row = lyn_arr_get(rows, 0);
        int64_t last = lyn_obj_get_int(row, "last_minute", -1), busy = lyn_obj_get_int(row, "busy_until", 0);
        bool there = row != NULL, taken = there && (last >= minute || (busy > now && !gone(lyn_obj_get_str(row, "owner", ""))));
        lyn_free(rows);
        if (taken) return false;
        /* Only one of those that saw the same row changes it: it is asked for with what it was */
        p = lyn_arr();
        if (there) {
            lyn_arr_push(p, lyn_int(minute)); lyn_arr_push(p, lyn_int(now + LYN_ONCE_LEASE)); lyn_arr_push(p, lyn_str(me));
            lyn_arr_push(p, lyn_str(task)); lyn_arr_push(p, lyn_int(last)); lyn_arr_push(p, lyn_int(busy));
        } else {
            lyn_arr_push(p, lyn_str(task)); lyn_arr_push(p, lyn_int(minute)); lyn_arr_push(p, lyn_int(now + LYN_ONCE_LEASE)); lyn_arr_push(p, lyn_str(me));
        }
        int64_t n = lyn_own_exec(db, there ? "UPDATE lyn_schedule SET last_minute = ?, busy_until = ?, owner = ? WHERE task = ? AND last_minute = ? AND busy_until = ?"
            : "INSERT INTO lyn_schedule (task, last_minute, busy_until, owner) VALUES (?, ?, ?, ?) ON CONFLICT DO NOTHING", p);
        lyn_free(p);
        if (n > 0) { *held = true; return true; }
        /* Another one was quicker: look again, and mostly this minute is taken then. Or it couldn't be written, as many write at once: a moment later it can */
        if (n < 0) { failed++; nanosleep(&(struct timespec){0, 20000000L * failed}, NULL); }
    }
    LynVal *p = list(task, -1, -1, NULL), *row = lyn_db_try(db, "SELECT last_minute FROM lyn_schedule WHERE task = ?", p);
    bool other = row && lyn_obj_get_int(lyn_arr_get(row, 0), "last_minute", -1) >= minute;
    lyn_free(row);
    lyn_free(p);
    if (other) return false;
    fprintf(stderr, "[lyn] The database can't say whether another process runs %s now, so it runs here\n", task);
    return true;
}

void lyn_once_release(LynDb *db, const char *task) {
    if (!db) return;
    char me[160];
    who(me);
    LynVal *p = list(task, -1, -1, me);
    lyn_db_exec(db, "UPDATE lyn_schedule SET busy_until = 0 WHERE task = ? AND owner = ?", p);
    lyn_free(p);
}
