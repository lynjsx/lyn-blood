#ifndef LYN_REMOTE_H
#define LYN_REMOTE_H

/* A database server instead of a file: PostgreSQL (lyn_pg.c) or MySQL and MariaDB (lyn_mysql.c), behind lyn_db.c, which holds
 * db->mu whenever it calls something of here. One connection, made again when the server ended it. */

#include "lyn_db.h"
#include "lyn_net.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    LynVal *rows;      /* [{column: value}], for the caller to free; NULL when nobody asked for them */
    int64_t changed;   /* rows that an INSERT, UPDATE or DELETE was about */
} LynDone;

typedef struct LynRemote {
    LynDbKind kind;
    char     *host, *user, *password, *name, *ca;
    int       port;
    int       tls;     /* 0 no, 1 yes, 2 yes, but whoever's certificate it is, -1 unless the server is on this network */
    LynConn  *c;
    bool      open;    /* a transaction is */
    bool      failed;  /* and a statement in it has failed: PostgreSQL takes no more before the rollback */
    bool      lost;    /* the connection ended while one was: nothing runs until the app has heard of it */
    bool      off;     /* what comes next can't be understood any more */
    int64_t   id, changed; /* MySQL says both with every answer */
    int64_t   again;   /* not before this second: the server couldn't be reached */
    int       seconds; /* a statement may take so many */
    uint32_t  number;  /* the server's for this connection */
    uint8_t   seq;     /* MySQL counts its packets */
    bool      maria;
    char      why[512];
} LynRemote;

/* postgres://user:password@host:5432/name?sslmode=… or mysql://…; no connection is made yet. NULL with why. */
LynRemote *lyn_remote_new(const char *url, char *why, size_t cap);
void       lyn_remote_free(LynRemote *r);
bool       lyn_remote_is_url(const char *url);
/* "postgres://host:5432/name": what may be shown (free it) */
char      *lyn_remote_shown(const LynRemote *r);

/* One statement; params: a list for its ?, an object for its :names, or NULL. false: r->why */
bool       lyn_remote_run(LynRemote *r, const char *sql, const LynVal *params, bool rows, LynDone *done);
/* One or more without values, as a file of migrations has them */
bool       lyn_remote_script(LynRemote *r, const char *sql, int64_t *changed);
bool       lyn_remote_in_transaction(const LynRemote *r);
/* What was open is rolled back; true when something was */
bool       lyn_remote_end(LynRemote *r);

/* Is there another statement behind the first one? */
bool       lyn_sql_is_more(LynDbKind kind, const char *sql);

/* For the two drivers */
bool       lyn_remote_fail(LynRemote *r, const char *fmt, ...);
/* The answer can't be followed any more: the connection ends */
bool       lyn_remote_broken(LynRemote *r, const char *what);
/* A value of text that the server sent, as what it is */
LynVal    *lyn_remote_number(const char *s, size_t n);
char      *lyn_remote_text(const LynVal *v, size_t *n); /* a parameter as text (free it) */
bool       lyn_pg_sign_in(LynRemote *r);
bool       lyn_pg_run(LynRemote *r, const char *sql, const LynVal *params, bool rows, LynDone *done);
bool       lyn_pg_script(LynRemote *r, const char *sql, int64_t *changed);
void       lyn_pg_bye(LynRemote *r);
bool       lyn_mysql_sign_in(LynRemote *r);
bool       lyn_mysql_run(LynRemote *r, const char *sql, const LynVal *params, bool rows, LynDone *done);
void       lyn_mysql_bye(LynRemote *r);

/* ---------------- Lyn's own tables ---------------- */

/* The same SQL for every database: it is written as SQLite takes it, and becomes what this one takes. Only for Lyn's own
 * statements, never for an app's. lyn_own_sql gives the text (free it). */
char      *lyn_own_sql(const LynDb *db, const char *sql);
bool       lyn_own_script(LynDb *db, const char *sql);
int64_t    lyn_own_exec(LynDb *db, const char *sql, const LynVal *params);
/* Until the end of this transaction nobody else changes this table (SQLite: nobody else writes at all) */
bool       lyn_own_lock(LynDb *db, const char *table);

#ifdef __cplusplus
}
#endif

#endif
