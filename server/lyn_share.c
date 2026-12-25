/* Live events between processes: the app's database, Redis or a Mercure hub */
#define _POSIX_C_SOURCE 200809L
#include "lyn_share.h"
#include "lyn_tx.h"
#include "lyn_client.h"
#include "lyn_crypto.h"
#include "lyn_net.h"
#include "lyn_remote.h"
#include "lyn_names.h"
#include "lyn_ascii.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { DATABASE = 1, REDIS, MERCURE };
enum { KEEP_MS = 3600 * 1000, LOOK_MS = 250, NET_MS = 3000, WAITING = 10000, PING_MS = 30000 };

typedef struct Event { char *channel, *json; int64_t at; struct Event *next; } Event; /* json: the payload */

struct LynShare {
    int             driver;
    LynDb          *app;             /* whose transactions an event waits for */
    pthread_t       thread;
    bool            running, listens, stop;
    pthread_mutex_t mu;              /* first, last, waiting, stop, listens */
    Event          *first, **last;
    size_t          waiting;
    int             wake[2];
    bool            synced;          /* the numbers here are those of the store */
    int64_t         told, again;     /* when a failure was last said; not before this moment */
    /* database */
    char           *url, *path;
    LynDb          *db;
    unsigned        sent;
    /* Redis */
    char           *host, *user, *password;
    int             port, number;
    bool            tls;
    LynConn        *out, *in;
    int64_t         heard, pinged;
    /* Mercure */
    char           *hub, *publisher, *subscriber, *topics;
    /* lyn_redis_ask: why it failed is told here, and not in the terminal */
    char           *why;
    size_t          cap;
};

static int64_t clock_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void event_free(Event *e) { if (e) { free(e->channel); free(e->json); free(e); } }

static bool failed(struct LynShare *s, const char *why) {
    int64_t now = clock_ms();
    if (s->why) { snprintf(s->why, s->cap, "%s", why); return false; }
    s->synced = false;
    s->again = now + 1000;
    if (now - s->told > 10000) fprintf(stderr, "[lyn] Live events reach only the pages of this process now: %.300s\n", why);
    if (now - s->told > 10000) s->told = now;
    return false;
}

/* The next number, when the store can't give one */
static int64_t own_number(LynLive *l) { int64_t c = lyn_live_latest(l) + 1, now = clock_ms(); return c > now ? c : now; }

static void take(LynLive *l, int64_t id, const char *channel, const char *json, int64_t at) {
    LynVal *v = lyn_json_own(json, NULL, 0);
    lyn_live_take(l, id, channel, v, at);
    lyn_free(v);
}

/* ---------------- Through the database ---------------- */

static bool db_ready(struct LynShare *s) {
    if (s->db) return true;
    char why[600] = "it can't be opened";
    s->db = s->url ? lyn_db_open_url(s->url, why, sizeof(why)) : lyn_db_open(s->path);
    if (!s->db) return failed(s, why);
    s->db->quiet = true;
    s->db->log_queries = false;
    if (lyn_own_script(s->db, "CREATE TABLE IF NOT EXISTS lyn_live_events (id BIGINT NOT NULL PRIMARY KEY, channel VARCHAR(250) NOT NULL, payload TEXT NOT NULL, created_at BIGINT NOT NULL);"
                              "CREATE TABLE IF NOT EXISTS lyn_live_number (name VARCHAR(20) NOT NULL PRIMARY KEY, id BIGINT NOT NULL)")
        && lyn_own_exec(s->db, "INSERT INTO lyn_live_number (name, id) VALUES ('last', 0) ON CONFLICT DO NOTHING", NULL) >= 0) return true;
    failed(s, s->db->last_err);
    lyn_db_close(s->db);
    s->db = NULL;
    return false;
}

/* The next number, not below least, and with e its event. The row of the number stays locked until the commit, so whoever sees an
 * event has seen all with a lower number: none is passed over. */
static int64_t db_number(struct LynShare *s, int64_t least, const Event *e) {
    if (!db_ready(s)) return 0;
    LynDb *db = s->db;
    int64_t id = 0;
    bool ok = lyn_db_begin(db);
    if (ok) {
        LynVal *p = lyn_arr();
        lyn_arr_push(p, lyn_int(least));
        lyn_arr_push(p, lyn_int(least));
        ok = lyn_db_exec(db, "UPDATE lyn_live_number SET id = CASE WHEN id + 1 > ? THEN id + 1 ELSE ? END WHERE name = 'last'", p) == 1;
        lyn_free(p);
        LynVal *row = ok ? lyn_db_query_one(db, "SELECT id FROM lyn_live_number WHERE name = 'last'", NULL) : NULL;
        id = lyn_obj_get_int(row, "id", 0);
        lyn_free(row);
        ok = ok && id > 0;
    }
    if (ok && e) {
        LynVal *p = lyn_arr();
        lyn_arr_push(p, lyn_int(id));
        lyn_arr_push(p, lyn_str(e->channel));
        lyn_arr_push(p, lyn_str(e->json));
        lyn_arr_push(p, lyn_int(e->at));
        ok = lyn_db_exec(db, "INSERT INTO lyn_live_events (id, channel, payload, created_at) VALUES (?, ?, ?, ?)", p) == 1;
        lyn_free(p);
    }
    if (ok) ok = lyn_db_commit(db);
    if (!ok) { char why[512]; snprintf(why, sizeof(why), "%s", db->last_err); lyn_db_undo(db); failed(s, why); return 0; }
    if (e && ++s->sent % 100 == 0) {
        LynVal *p = lyn_arr();
        lyn_arr_push(p, lyn_int(clock_ms() - KEEP_MS));
        lyn_db_exec(db, "DELETE FROM lyn_live_events WHERE id < ?", p);
        lyn_free(p);
    }
    return id;
}

static void db_look(struct LynShare *s, LynLive *l) {
    for (int more = 1; more;) {
        if (!db_ready(s)) return;
        LynVal *p = lyn_arr();
        lyn_arr_push(p, lyn_int(lyn_live_latest(l)));
        LynVal *rows = lyn_db_try(s->db, "SELECT id, channel, payload, created_at FROM lyn_live_events WHERE id > ? ORDER BY id LIMIT 200", p);
        lyn_free(p);
        if (!rows) { failed(s, s->db->last_err); return; }
        for (size_t i = 0; i < lyn_arr_len(rows); i++) {
            const LynVal *r = lyn_arr_get(rows, i);
            take(l, lyn_obj_get_int(r, "id", 0), lyn_obj_get_str(r, "channel", ""), lyn_obj_get_str(r, "payload", "null"), lyn_obj_get_int(r, "created_at", 0));
        }
        more = lyn_arr_len(rows) == 200;
        lyn_free(rows);
    }
}

/* ---------------- Through Redis ---------------- */

/* A whole answer: text, a number as text, null, or a list of them. NULL: the connection is of no use any more. */
static LynVal *answer(LynConn *c, int deep) {
    char line[600];
    if (deep > 4 || !lyn_conn_line(c, line, sizeof(line))) return NULL;
    line[strcspn(line, "\r\n")] = '\0';
    long n = strtol(line + 1, NULL, 10);
    switch (*line) {
        case '+': case ':': return lyn_str(line + 1);
        case '-': { LynVal *e = lyn_obj(); lyn_obj_set_str(e, "error", line + 1); return e; }
        case '$': {
            if (n < 0) return lyn_null();
            if (n > 512 * 1024 * 1024) return NULL; /* no value of Redis is larger */
            char *b = (char *)malloc((size_t)n + 2);
            LynVal *v = lyn_conn_read_all(c, b, (size_t)n + 2) ? lyn_strn(b, (size_t)n) : NULL;
            free(b);
            return v;
        }
        case '*': {
            LynVal *list = lyn_arr();
            for (long i = 0; i < n; i++) {
                LynVal *v = i < 100000 ? answer(c, deep + 1) : NULL;
                if (!v) { lyn_free(list); return NULL; }
                lyn_arr_push(list, v);
            }
            return list;
        }
    }
    return NULL;
}

static bool say(LynConn *c, const char *const *args) {
    LynBuf b;
    lynbuf_init(&b);
    size_t n = 0;
    while (args[n]) n++;
    lynbuf_appendf(&b, "*%zu\r\n", n);
    for (size_t i = 0; i < n; i++) { lynbuf_appendf(&b, "$%zu\r\n", strlen(args[i])); lynbuf_puts(&b, args[i]); lynbuf_puts(&b, "\r\n"); }
    lyn_conn_limit(c, NET_MS);
    bool ok = lyn_conn_write(c, b.data, b.len);
    lynbuf_free(&b);
    return ok;
}

/* One command and its answer; NULL with why */
static LynVal *command(LynConn *c, char *why, size_t cap, const char *const *args) {
    LynVal *v = say(c, args) ? answer(c, 0) : NULL;
    if (!v) snprintf(why, cap, "Redis: %.200s", *lyn_conn_error(c) ? lyn_conn_error(c) : "an answer that can't be read");
    else if (v->type == LYN_OBJ) { snprintf(why, cap, "Redis: %.200s", lyn_obj_get_str(v, "error", "")); lyn_free(v); v = NULL; }
    return v;
}
#define COMMAND(c, ...) command(c, why, sizeof(why), (const char *const[]){__VA_ARGS__, NULL})

static LynConn *redis_open(struct LynShare *s) {
    char why[400] = "", number[16];
    LynConn *c = lyn_conn_open(s->host, s->port, NET_MS, false, why, sizeof(why));
    bool ok = c && (!s->tls || lyn_conn_tls(c, s->host, NULL, true, why, sizeof(why)));
    if (ok && *s->password) { LynVal *v = *s->user ? COMMAND(c, "AUTH", s->user, s->password) : COMMAND(c, "AUTH", s->password); ok = v != NULL; lyn_free(v); }
    snprintf(number, sizeof(number), "%d", s->number);
    if (ok && s->number) { LynVal *v = COMMAND(c, "SELECT", number); ok = v != NULL; lyn_free(v); }
    if (ok) return c;
    if (c) lyn_conn_close(c);
    failed(s, why);
    return NULL;
}

/* The scripts, keys and events are those of Lyn PHP, so apps in several languages can share one Redis. An event is numbered,
 * kept and sent in one step, and its number is never below the clock's: a Redis that lost its data doesn't begin at 1 again. */
static const char *const SEND =
    "local id = redis.call('INCR', KEYS[1]) if id < tonumber(ARGV[4]) then id = tonumber(ARGV[4]) redis.call('SET', KEYS[1], string.format('%.0f', id)) end "
    "local event = '{\"id\":' .. string.format('%.0f', id) .. ',' .. string.sub(ARGV[1], 2) "
    "redis.call('ZADD', KEYS[2], string.format('%.0f', id), event) redis.call('ZREMRANGEBYRANK', KEYS[2], 0, -(tonumber(ARGV[2]) + 1)) "
    "redis.call('EXPIRE', KEYS[2], ARGV[3]) redis.call('PUBLISH', KEYS[3], event) return string.format('%.0f', id)";
static const char *const NUMBER =
    "local id = tonumber(redis.call('GET', KEYS[1]) or '0') if id < tonumber(ARGV[1]) then id = tonumber(ARGV[1]) redis.call('SET', KEYS[1], string.format('%.0f', id)) end return string.format('%.0f', id)";

static int64_t redis_number(struct LynShare *s, int64_t least, const Event *e) {
    if (!s->out && !(s->out = redis_open(s))) return 0;
    char why[400] = "", at[32];
    snprintf(at, sizeof(at), "%lld", (long long)least);
    LynVal *v;
    if (e) {
        LynVal *name = lyn_str(e->channel);
        char *quoted = lyn_json_stringify(name);
        LynBuf ev, ch, sub;
        lynbuf_init(&ev); lynbuf_init(&ch); lynbuf_init(&sub);
        lynbuf_appendf(&ev, "{\"channel\":%s,\"event\":\"update\",\"payload\":", quoted);
        lynbuf_puts(&ev, e->json);
        lynbuf_appendf(&ev, ",\"createdAt\":%lld}", (long long)e->at);
        lynbuf_appendf(&ch, "lyn:live:ch:%s", e->channel);
        lynbuf_appendf(&sub, "lyn:live:pubsub:%s", e->channel);
        v = COMMAND(s->out, "EVAL", SEND, "3", "lyn:live:seq", ch.data, sub.data, ev.data, "500", "3600", at);
        lynbuf_free(&ev); lynbuf_free(&ch); lynbuf_free(&sub);
        free(quoted);
        lyn_free(name);
    } else v = COMMAND(s->out, "EVAL", NUMBER, "1", "lyn:live:seq", at);
    int64_t id = v ? lyn_to_int(v) : 0;
    lyn_free(v);
    if (id > 0) return id;
    lyn_conn_close(s->out);
    s->out = NULL;
    failed(s, *why ? why : "Redis gave no number");
    return 0;
}

static void redis_deaf(struct LynShare *s, const char *why) {
    if (s->in) lyn_conn_close(s->in);
    s->in = NULL;
    failed(s, why);
}

/* false: it isn't listening, so what others send now would be missed */
static bool redis_hear(struct LynShare *s, LynLive *l) {
    if (!s->in) {
        char why[400] = "";
        if (!(s->in = redis_open(s))) return false;
        LynVal *v = COMMAND(s->in, "PSUBSCRIBE", "lyn:live:pubsub:*");
        if (!v) { redis_deaf(s, why); return false; }
        lyn_free(v);
        s->heard = s->pinged = clock_ms();
        s->synced = false;
    }
    if (!s->synced) return true; /* the numbers first */
    while (lyn_conn_wait(s->in, 0) != 0) {
        lyn_conn_limit(s->in, NET_MS);
        LynVal *m = answer(s->in, 0);
        if (!m) { redis_deaf(s, "Redis hung up"); return false; }
        s->heard = clock_ms();
        if (lyn_arr_len(m) == 4 && strcmp(lyn_as_str(lyn_arr_get(m, 0), ""), "pmessage") == 0) {
            const char *text = lyn_as_str(lyn_arr_get(m, 3), "");
            LynVal *e = lyn_json_parse_ex(text, strlen(text), 0, LYN_JSON_OWN_DEPTH + 1, NULL, 0); /* the payload stands one level down */
            if (e && e->type == LYN_OBJ) lyn_live_take(l, lyn_obj_get_int(e, "id", 0), lyn_obj_get_str(e, "channel", ""), lyn_obj_get(e, "payload"), lyn_obj_get_int(e, "createdAt", 0));
            lyn_free(e);
        }
        lyn_free(m);
    }
    int64_t now = clock_ms();
    if (now - s->heard > 3 * PING_MS) { redis_deaf(s, "Redis is silent"); return false; }
    if (now - s->pinged > PING_MS) { s->pinged = now; say(s->in, (const char *const[]){"PING", NULL}); }
    return true;
}

/* ---------------- To a Mercure hub ---------------- */

char *lyn_jwt(const LynVal *claims, const char *secret) {
    static const char HEAD[] = "{\"alg\":\"HS256\",\"typ\":\"JWT\"}";
    char *js = lyn_json_stringify(claims), *a = lyn_b64_encode((const uint8_t *)HEAD, sizeof(HEAD) - 1, true), *b = lyn_b64_encode((const uint8_t *)js, strlen(js), true);
    LynBuf t;
    lynbuf_init(&t);
    lynbuf_appendf(&t, "%s.", a);
    lynbuf_puts(&t, b);
    uint8_t mac[32];
    lyn_hmac_sha256((const uint8_t *)secret, strlen(secret), (const uint8_t *)t.data, t.len, mac);
    char *c = lyn_b64_encode(mac, 32, true);
    lynbuf_putc(&t, '.');
    lynbuf_puts(&t, c);
    free(js); free(a); free(b); free(c);
    return lynbuf_steal(&t);
}

static void escaped(LynBuf *b, const char *s) {
    for (; *s; s++) if (isalnum((unsigned char)*s) || strchr("-_.~", *s)) lynbuf_putc(b, *s); else lynbuf_appendf(b, "%%%02X", (unsigned char)*s);
}

static char *token(const char *does, LynVal *topics, int64_t until, const char *key) {
    LynVal *claims = lyn_obj(), *m = lyn_obj();
    lyn_obj_set(m, does, topics);
    lyn_obj_set(claims, "mercure", m);
    lyn_obj_set_int(claims, "exp", until);
    char *t = lyn_jwt(claims, key);
    lyn_free(claims);
    return t;
}

static LynVal *topic_of(const struct LynShare *s, const char *channel) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, s->topics);
    escaped(&b, channel);
    LynVal *v = lyn_strn(b.data, b.len);
    lynbuf_free(&b);
    return v;
}

static bool mercure_send(struct LynShare *s, int64_t id, const Event *e) {
    LynVal *form = lyn_obj(), *topics = lyn_arr(), *topic = topic_of(s, e->channel), *name = lyn_str(e->channel);
    char *quoted = lyn_json_stringify(name), *mark = lyn_random_hex(4), sse[64], why[300] = "";
    LynBuf data;
    lynbuf_init(&data);
    lynbuf_appendf(&data, "{\"id\":%lld,\"channel\":%s,\"event\":\"update\",\"payload\":", (long long)id, quoted);
    lynbuf_puts(&data, e->json);
    lynbuf_appendf(&data, ",\"createdAt\":%lld}", (long long)e->at);
    snprintf(sse, sizeof(sse), "%lld-%s", (long long)id, mark);
    lyn_obj_set(form, "topic", lyn_clone(topic));
    lyn_obj_set(form, "data", lyn_strn(data.data, data.len));
    lyn_obj_set_str(form, "id", sse);
    lyn_obj_set_str(form, "private", "on");
    lyn_arr_push(topics, topic);
    char *bearer = token("publish", topics, (int64_t)time(NULL) + 60, s->publisher);
    LynCall c;
    memset(&c, 0, sizeof(c));
    c.form = form;
    c.bearer = bearer;
    c.timeout = 3;
    c.no_redirects = true;
    LynReply r;
    memset(&r, 0, sizeof(r));
    bool ok = lyn_http_call(s->hub, &c, &r, why, sizeof(why)) && http_ok(&r);
    if (!ok) {
        char said[400];
        if (r.status) snprintf(said, sizeof(said), "the Mercure hub answers %d", r.status); else snprintf(said, sizeof(said), "the Mercure hub: %.300s", why);
        failed(s, said);
    }
    lyn_http_reply_free(&r);
    free(bearer); free(mark); free(quoted);
    lynbuf_free(&data);
    lyn_free(form); lyn_free(name); /* the token has the topics */
    return ok;
}

LynVal *lyn_share_hub(LynLive *l, const char *channels) {
    struct LynShare *s = l->share;
    if (!s || s->driver != MERCURE) return NULL;
    LynVal *topics = lyn_arr(), *out = lyn_obj();
    LynBuf url;
    lynbuf_init(&url);
    lynbuf_puts(&url, s->hub);
    char sign = strchr(s->hub, '?') ? '&' : '?';
    for (const char *p = channels; *p;) {
        size_t n = strcspn(p, ",");
        char *name = lyn_strndup(p, n);
        if (*name) {
            LynVal *t = topic_of(s, name);
            lynbuf_putc(&url, sign);
            sign = '&';
            lynbuf_puts(&url, "topic=");
            escaped(&url, lyn_as_str(t, ""));
            lyn_arr_push(topics, t);
        }
        free(name);
        p += n + (p[n] ? 1 : 0);
    }
    char *t = token("subscribe", topics, (int64_t)time(NULL) + 300, s->subscriber);
    lynbuf_appendf(&url, "%cauthorization=", sign);
    escaped(&url, t);
    lyn_obj_set_str(out, "hub", s->hub);
    lyn_obj_set_str(out, "token", t);
    lyn_obj_set(out, "hubUrl", lyn_strn(url.data, url.len));
    lynbuf_free(&url);
    free(t);
    return out;
}

/* ---------------- The thread ---------------- */

/* A number from the store, and with e the event sent. A connection that had ended meanwhile is made anew. */
static int64_t number(struct LynShare *s, int64_t least, const Event *e) {
    int64_t id = 0;
    for (int round = 0; round < 2 && !id; round++) id = s->driver == DATABASE ? db_number(s, least, e) : redis_number(s, least, e);
    if (id) s->again = 0;
    return id;
}

/* Sends one event; when the store can't be reached the pages of this process hear it all the same */
static void send_one(struct LynShare *s, LynLive *l, const Event *e) {
    int64_t least = own_number(l);
    if (s->driver == MERCURE) { take(l, least, e->channel, e->json, e->at); if (clock_ms() >= s->again) mercure_send(s, least, e); return; }
    if (clock_ms() < s->again || !number(s, clock_ms(), e)) take(l, least, e->channel, e->json, e->at);
}

static void listen_once(struct LynShare *s, LynLive *l) {
    if (s->driver == MERCURE || clock_ms() < s->again) return;
    if (s->driver == REDIS && !redis_hear(s, l)) return;
    if (!s->synced) { /* from here on: whoever saw something before that may have missed what came in between */
        int64_t id = number(s, own_number(l), NULL);
        if (!id) return;
        lyn_live_lose(l, id);
        s->synced = true;
    }
    if (s->driver == DATABASE) db_look(s, l); else redis_hear(s, l);
}

static void *run(void *arg) {
    LynLive *l = (LynLive *)arg;
    struct LynShare *s = l->share;
    int64_t until = 0;
    for (;;) {
        pthread_mutex_lock(&s->mu);
        Event *e = s->first;
        if (e && !(s->first = e->next)) s->last = &s->first;
        if (e) s->waiting--;
        bool listens = s->listens, stop = s->stop;
        pthread_mutex_unlock(&s->mu);
        if (stop && !until) until = clock_ms() + 3000;
        if (e) { if (!stop || clock_ms() < until) send_one(s, l, e); event_free(e); continue; }
        if (stop) break;
        if (listens) listen_once(s, l);
        struct pollfd p[2] = {{s->wake[0], POLLIN, 0}, {s->in ? lyn_conn_fd(s->in) : -1, POLLIN, 0}};
        if (poll(p, s->in ? 2 : 1, listens ? LOOK_MS : 5000) > 0 && p[0].revents) { char many[64]; ssize_t n = read(s->wake[0], many, sizeof(many)); (void)n; }
    }
    return NULL;
}

static void wake(struct LynShare *s) { ssize_t n = write(s->wake[1], "", 1); (void)n; }

/* s->mu is held */
static void begin(LynLive *l) {
    struct LynShare *s = l->share;
    if (!s->running && !s->stop) s->running = pthread_create(&s->thread, NULL, run, l) == 0;
}

typedef struct { LynLive *l; Event *e; } Ready;

static void push(void *arg) {
    Ready *r = (Ready *)arg;
    struct LynShare *s = r->l->share;
    pthread_mutex_lock(&s->mu);
    begin(r->l);
    if (s->running && s->waiting < WAITING) { *s->last = r->e; s->last = &r->e->next; s->waiting++; r->e = NULL; }
    pthread_mutex_unlock(&s->mu);
    wake(s);
}
static void drop(void *arg) { Ready *r = (Ready *)arg; event_free(r->e); free(r); }

void lyn_share_emit(LynLive *l, const char *channel, const LynVal *payload) {
    if (strlen(channel) > 250) { fprintf(stderr, "[lyn] " LYN_SAY_LIVE_EMIT ": the name of a channel takes 250 characters at most\n"); return; }
    if (!lyn_json_keeps(payload, "A value of " LYN_SAY_LIVE_EMIT)) return;
    Event *e = (Event *)calloc(1, sizeof(Event));
    e->channel = lyn_strdup(channel);
    e->json = payload ? lyn_json_stringify(payload) : lyn_strdup("{}"); /* as in memory */
    e->at = (int64_t)time(NULL);
    Ready *r = (Ready *)malloc(sizeof(Ready));
    r->l = l;
    r->e = e;
    lyn_db_after(l->share->app, push, r, drop);
}

void lyn_share_listen(LynLive *l) {
    struct LynShare *s = l->share;
    if (!s) return;
    pthread_mutex_lock(&s->mu);
    s->listens = true;
    begin(l);
    pthread_mutex_unlock(&s->mu);
    wake(s);
}

void lyn_share_close(LynLive *l) {
    struct LynShare *s = l->share;
    if (!s) return;
    pthread_mutex_lock(&s->mu);
    s->stop = true;
    bool running = s->running;
    pthread_mutex_unlock(&s->mu);
    wake(s);
    if (running) pthread_join(s->thread, NULL);
    l->share = NULL;
    while (s->first) { Event *e = s->first; s->first = e->next; event_free(e); }
    if (s->db) lyn_db_close(s->db);
    if (s->in) lyn_conn_close(s->in);
    if (s->out) lyn_conn_close(s->out);
    close(s->wake[0]); close(s->wake[1]);
    pthread_mutex_destroy(&s->mu);
    free(s->url); free(s->path); free(s->host); free(s->user); free(s->password); free(s->hub); free(s->publisher); free(s->subscriber); free(s->topics);
    free(s);
}

/* redis://user:password@host:6379/2, rediss:// with TLS */
static bool redis_address(struct LynShare *s, const char *url, char *why, size_t cap) {
    s->tls = lyn_strncasecmp(url, "rediss://", 9) == 0;
    if (!s->tls && lyn_strncasecmp(url, "redis://", 8) != 0) { snprintf(why, cap, "REDIS_URL begins with redis:// or rediss://"); return false; }
    LynBuf as; /* read as an address of a database: the same parts, except that a user and a number may be missing */
    lynbuf_init(&as);
    const char *p = strstr(url, "://") + 3, *slash = strchr(p, '/'), *end = slash ? slash : p + strlen(p), *at = NULL;
    for (const char *q = p; q < end; q++) if (*q == '@') at = q;
    lynbuf_appendf(&as, "postgres://%s%.*s%s%.*s/%s", !at ? "none@" : *p == ':' ? "none" : "", at ? (int)(at + 1 - p) : 0, p, "", (int)(end - (at ? at + 1 : p)), at ? at + 1 : p, slash && slash[1] ? slash + 1 : "0");
    char said[200] = "";
    LynRemote *r = lyn_remote_new(as.data, said, sizeof(said));
    lynbuf_free(&as);
    if (!r) { snprintf(why, cap, "REDIS_URL can't be read: redis://:password@host:6379/0"); return false; }
    bool port = strchr(at ? at : p, ':') != NULL && strchr(at ? at : p, ':') < end;
    s->host = lyn_strdup(r->host);
    s->port = port ? r->port : 6379;
    s->user = lyn_strdup(strcmp(r->user, "none") == 0 ? "" : r->user);
    s->password = lyn_strdup(r->password);
    s->number = atoi(r->name);
    lyn_remote_free(r);
    return true;
}

LynVal *lyn_redis_ask(const char *url, const LynVal *commands, char *why, size_t cap) {
    struct LynShare s = {.why = why, .cap = cap};
    if (!redis_address(&s, url, why, cap)) return NULL;
    LynVal *out = lyn_arr();
    LynConn *c = lyn_arr_len(commands) ? redis_open(&s) : NULL;
    bool ok = c || !lyn_arr_len(commands);
    for (size_t i = 0; ok && i < lyn_arr_len(commands); i++) {
        const LynVal *is = lyn_arr_get(commands, i);
        const char **args = (const char **)calloc(lyn_arr_len(is) + 1, sizeof(char *));
        for (size_t k = 0; k < lyn_arr_len(is); k++) args[k] = lyn_as_str(lyn_arr_get(is, k), "");
        LynVal *v = say(c, args) ? answer(c, 0) : NULL;
        free(args);
        ok = v != NULL;
        if (!ok) snprintf(why, cap, "Redis stopped in the middle of an answer");
        else if (v->type == LYN_OBJ) { snprintf(why, cap, "Redis: %.200s", lyn_obj_get_str(v, "error", "")); lyn_free(v); v = lyn_null(); }
        if (v) lyn_arr_push(out, v);
    }
    if (c) lyn_conn_close(c);
    free(s.host); free(s.user); free(s.password);
    if (!ok) { lyn_free(out); out = NULL; }
    return out;
}

bool lyn_share_open(LynLive *l, const LynEnv *env, LynDb *db, const char *path, char *why, size_t cap) {
    const char *is = lyn_env_get(env, "LIVE_STORE", "");
    if (!*is || strcmp(is, "memory") == 0) return true;
    struct LynShare *s = (struct LynShare *)calloc(1, sizeof(struct LynShare));
    bool ok = true;
    s->last = &s->first;
    s->app = db;
    s->wake[0] = s->wake[1] = -1;
    pthread_mutex_init(&s->mu, NULL);
    if (strcmp(is, "database") == 0) {
        s->driver = DATABASE;
        const char *url = lyn_env_get(env, "DATABASE_URL", "");
        if (*url) s->url = lyn_strdup(url); else if (path && *path) s->path = lyn_strdup(path);
        if (!(ok = s->url || s->path)) snprintf(why, cap, "LIVE_STORE=database needs a database that isn't in memory");
    } else if (strcmp(is, "redis") == 0) {
        s->driver = REDIS;
        const char *url = lyn_env_get(env, "REDIS_URL", "");
        if (*url) ok = redis_address(s, url, why, cap);
        else {
            s->host = lyn_strdup(lyn_env_get(env, "REDIS_HOST", "127.0.0.1"));
            s->port = atoi(lyn_env_get(env, "REDIS_PORT", "6379"));
            s->user = lyn_strdup("");
            s->password = lyn_strdup("");
        }
    } else if (strcmp(is, "mercure") == 0) {
        s->driver = MERCURE;
        const char *hub = lyn_env_get(env, "MERCURE_URL", ""), *key = lyn_env_get(env, "MERCURE_PUBLISHER_KEY", ""), *sub = lyn_env_get(env, "MERCURE_SUBSCRIBER_KEY", "");
        s->hub = lyn_strdup(hub);
        s->publisher = lyn_strdup(key);
        s->subscriber = lyn_strdup(*sub ? sub : key);
        s->topics = lyn_strdup(lyn_env_get(env, "MERCURE_TOPICS", "https://lyn.local/live/"));
        ok = (strncmp(hub, "https://", 8) == 0 || strncmp(hub, "http://", 7) == 0) && *key;
        if (!ok) snprintf(why, cap, "LIVE_STORE=mercure needs MERCURE_URL, an address with http:// or https://, and MERCURE_PUBLISHER_KEY");
    } else { ok = false; snprintf(why, cap, "LIVE_STORE=%.40s isn't memory, database, redis or mercure", is); }
    if (ok && pipe(s->wake) != 0) { ok = false; snprintf(why, cap, "LIVE_STORE: no pipe"); }
    for (int i = 0; ok && i < 2; i++) { fcntl(s->wake[i], F_SETFL, O_NONBLOCK); fcntl(s->wake[i], F_SETFD, FD_CLOEXEC); }
    l->share = s;
    if (!ok) lyn_share_close(l);
    return ok;
}
