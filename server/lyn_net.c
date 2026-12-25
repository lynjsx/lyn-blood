/* TCP and TLS as a client */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#include "lyn_net.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct LynConn {
    int     fd;
    void   *ssl, *ctx;
    int64_t until;             /* of the monotonic clock, in milliseconds */
    char    err[300];
    uint8_t in[16384];         /* what came and wasn't read yet */
    size_t  at, end;
};

static int64_t ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---------------- Addresses ---------------- */

static bool ip4_private(uint32_t ip) {
    static const struct { uint32_t net; int bits; } NOT[] = {
        {0x00000000, 8}, {0x0a000000, 8}, {0x64400000, 10}, {0x7f000000, 8}, {0xa9fe0000, 16}, {0xac100000, 12}, {0xc0000000, 24}, {0xc0000200, 24},
        {0xc0586300, 24}, {0xc0a80000, 16}, {0xc6120000, 15}, {0xc6336400, 24}, {0xcb007100, 24}, {0xe0000000, 3}};
    for (size_t i = 0; i < sizeof(NOT) / sizeof(*NOT); i++) if ((ip ^ NOT[i].net) >> (32 - NOT[i].bits) == 0) return true;
    return false;
}

static uint32_t four(const uint8_t *b) { return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3]; }

bool lyn_address_is_private(const struct sockaddr *a) {
    if (a->sa_family == AF_INET) return ip4_private(ntohl(((const struct sockaddr_in *)(const void *)a)->sin_addr.s_addr));
    if (a->sa_family != AF_INET6) return true;
    const uint8_t *b = ((const struct sockaddr_in6 *)(const void *)a)->sin6_addr.s6_addr;
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff}, nat64[12] = {0, 0x64, 0xff, 0x9b};
    if (memcmp(b, mapped, 12) == 0 || memcmp(b, nat64, 12) == 0) return ip4_private(four(b + 12));
    if (b[0] == 0x20 && b[1] == 0x02) return ip4_private(four(b + 2)); /* 6to4 */
    if ((b[0] & 0xe0) != 0x20) return true;                            /* the internet is 2000::/3 */
    return b[0] == 0x20 && b[1] == 0x01 && (b[2] < 2 || (b[2] == 0x0d && b[3] == 0xb8));
}

/* ---------------- OpenSSL, loaded when it is needed ---------------- */

static struct {
    void *(*TLS_client_method)(void);
    void *(*SSL_CTX_new)(const void *);
    void (*SSL_CTX_free)(void *);
    long (*SSL_CTX_ctrl)(void *, int, long, void *);
    int (*SSL_CTX_set_default_verify_paths)(void *);
    int (*SSL_CTX_load_verify_locations)(void *, const char *, const char *);
    void (*SSL_CTX_set_verify)(void *, int, void *);
    void *(*SSL_new)(void *);
    void (*SSL_free)(void *);
    int (*SSL_set_fd)(void *, int);
    long (*SSL_ctrl)(void *, int, long, void *);
    int (*SSL_set1_host)(void *, const char *);
    void *(*SSL_get0_param)(void *);
    int (*SSL_connect)(void *);
    int (*SSL_read)(void *, void *, int);
    int (*SSL_write)(void *, const void *, int);
    int (*SSL_shutdown)(void *);
    int (*SSL_pending)(const void *);
    int (*SSL_get_error)(const void *, int);
    long (*SSL_get_verify_result)(const void *);
} S;
static struct {
    int (*X509_VERIFY_PARAM_set1_ip_asc)(void *, const char *);
    const char *(*X509_verify_cert_error_string)(long);
    unsigned long (*ERR_get_error)(void);
    void (*ERR_clear_error)(void);
    void (*ERR_error_string_n)(unsigned long, char *, size_t);
    void *(*BIO_new_mem_buf)(const void *, int);
    int (*BIO_free)(void *);
    void *(*PEM_read_bio_PUBKEY)(void *, void *, void *, void *);
    void (*EVP_PKEY_free)(void *);
    void *(*EVP_PKEY_CTX_new)(void *, void *);
    void (*EVP_PKEY_CTX_free)(void *);
    int (*EVP_PKEY_encrypt_init)(void *);
    int (*EVP_PKEY_CTX_set_rsa_padding)(void *, int);
    int (*EVP_PKEY_encrypt)(void *, unsigned char *, size_t *, const unsigned char *, size_t);
} C;
static bool g_there;
static char g_why[400];
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void *open_lib(const char *dir, const char *name) {
    char path[600];
    if (dir) snprintf(path, sizeof(path), "%s/%s", dir, name); else snprintf(path, sizeof(path), "%s", name);
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
}

static bool all_of(void *lib, void **to, const char *const *names) {
    for (int i = 0; names[i]; i++) if (!(to[i] = dlsym(lib, names[i]))) { snprintf(g_why, sizeof(g_why), "the OpenSSL of this computer has no %s: Lyn needs OpenSSL 3", names[i]); return false; }
    return true;
}

static void load(void) {
    static const char *const SSL_[] = {"TLS_client_method", "SSL_CTX_new", "SSL_CTX_free", "SSL_CTX_ctrl", "SSL_CTX_set_default_verify_paths", "SSL_CTX_load_verify_locations",
        "SSL_CTX_set_verify", "SSL_new", "SSL_free", "SSL_set_fd", "SSL_ctrl", "SSL_set1_host", "SSL_get0_param", "SSL_connect", "SSL_read", "SSL_write", "SSL_shutdown", "SSL_pending",
        "SSL_get_error", "SSL_get_verify_result", NULL};
    static const char *const CRY[] = {"X509_VERIFY_PARAM_set1_ip_asc", "X509_verify_cert_error_string", "ERR_get_error", "ERR_clear_error", "ERR_error_string_n", "BIO_new_mem_buf", "BIO_free",
        "PEM_read_bio_PUBKEY", "EVP_PKEY_free", "EVP_PKEY_CTX_new", "EVP_PKEY_CTX_free", "EVP_PKEY_encrypt_init", "EVP_PKEY_CTX_set_rsa_padding", "EVP_PKEY_encrypt", NULL};
#ifdef __APPLE__
    /* only from where OpenSSL is: the system's own library of that name ends the program that loads it */
    static const char *const DIRS[] = {"/opt/homebrew/opt/openssl@3/lib", "/usr/local/opt/openssl@3/lib", "/opt/homebrew/opt/openssl/lib", "/usr/local/opt/openssl/lib", "/opt/local/lib", "/opt/local/libexec/openssl3/lib", NULL};
    static const char *const NAMES[][2] = {{"libcrypto.3.dylib", "libssl.3.dylib"}, {"libcrypto.4.dylib", "libssl.4.dylib"}}, *const HOW = "brew install openssl@3";
#else
    static const char *const DIRS[] = {"", NULL};
    static const char *const NAMES[][2] = {{"libcrypto.so.3", "libssl.so.3"}, {"libcrypto.so.4", "libssl.so.4"}}, *const HOW = "the package libssl3 or openssl-libs";
#endif
    const char *own = getenv("LYN_OPENSSL_DIR"), *const only[] = {own, NULL}, *const *dirs = own && *own ? only : DIRS;
    void *ssl = NULL, *crypto = NULL;
    for (int i = 0; !ssl && dirs[i]; i++) for (int n = 0; !ssl && n < 2; n++) {
        crypto = open_lib(*dirs[i] ? dirs[i] : NULL, NAMES[n][0]); /* the two always from one place */
        ssl = crypto ? open_lib(*dirs[i] ? dirs[i] : NULL, NAMES[n][1]) : NULL;
        if (crypto && !ssl) dlclose(crypto);
    }
    if (!ssl) {
        snprintf(g_why, sizeof(g_why), "a connection with TLS needs OpenSSL 3, and %s isn't here. Install it (%s), or name its folder in LYN_OPENSSL_DIR", NAMES[0][1], HOW);
        return;
    }
    g_there = all_of(ssl, (void **)(void *)&S, SSL_) && all_of(crypto, (void **)(void *)&C, CRY);
}

bool lyn_tls_there(char *why, size_t cap) {
    pthread_once(&g_once, load);
    if (!g_there && why) snprintf(why, cap, "%s", g_why);
    return g_there;
}

/* ---------------- A connection ---------------- */

static bool failed(LynConn *c, const char *what) { if (!c->err[0]) snprintf(c->err, sizeof(c->err), "%s", what); return false; }

/* Waits for the socket until the time is over */
static bool ready(LynConn *c, short what) {
    for (;;) {
        int64_t left = c->until - ms_now();
        if (left <= 0) return failed(c, "it took too long");
        struct pollfd p = {c->fd, what, 0};
        int n = poll(&p, 1, left > 60000 ? 60000 : (int)left);
        if (n > 0) return true;
        if (n < 0 && errno != EINTR) return failed(c, strerror(errno));
    }
}

LynConn *lyn_conn_open(const char *host, int port, int ms, bool public_only, char *why, size_t cap) {
    char p[12];
    struct addrinfo want, *all = NULL;
    memset(&want, 0, sizeof(want));
    want.ai_socktype = SOCK_STREAM;
    snprintf(p, sizeof(p), "%d", port);
    if (port < 1 || port > 65535) { snprintf(why, cap, "%d is no port", port); return NULL; }
    int rc = getaddrinfo(host, p, &want, &all);
    if (rc != 0) { snprintf(why, cap, "no address for %.200s: %s", host, gai_strerror(rc)); return NULL; }
    /* Every one is looked at first, and only these are used: a second look-up could give others */
    for (struct addrinfo *a = all; a && public_only; a = a->ai_next) if (lyn_address_is_private(a->ai_addr)) {
        snprintf(why, cap, "%.200s leads to this computer or a private network", host);
        freeaddrinfo(all);
        return NULL;
    }
    LynConn *c = (LynConn *)calloc(1, sizeof(LynConn));
    c->fd = -1;
    int64_t end = ms_now() + ms;
    for (struct addrinfo *a = all; a && c->fd < 0; a = a->ai_next) {
        c->err[0] = '\0';
        int64_t left = end - ms_now();
        c->until = a->ai_next ? ms_now() + (left + 1) / 2 : end; /* the next one gets some of it, too */
        c->fd = socket(a->ai_family, SOCK_STREAM, 0);
        if (c->fd < 0) { failed(c, strerror(errno)); continue; }
        fcntl(c->fd, F_SETFD, FD_CLOEXEC);
        fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL, 0) | O_NONBLOCK);
        int on = 1, err = 0;
        socklen_t n = sizeof(err);
        setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
#ifdef SO_NOSIGPIPE
        setsockopt(c->fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
        bool ok = connect(c->fd, a->ai_addr, a->ai_addrlen) == 0;
        if (!ok && (errno == EINPROGRESS || errno == EINTR)) {
            ok = ready(c, POLLOUT) && getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &n) == 0 && err == 0;
            if (!ok && err) failed(c, strerror(err));
        } else if (!ok) failed(c, strerror(errno));
        if (!ok) { close(c->fd); c->fd = -1; }
    }
    freeaddrinfo(all);
    if (c->fd < 0) { snprintf(why, cap, "no connection to %.200s:%d: %s", host, port, c->err); free(c); return NULL; }
    c->until = end;
    c->err[0] = '\0';
    return c;
}

static bool ssl_failed(LynConn *c, const char *what) {
    char text[200] = "";
    unsigned long e = C.ERR_get_error();
    long v = c->ssl ? S.SSL_get_verify_result(c->ssl) : 0;
    if (v) snprintf(text, sizeof(text), "%s", C.X509_verify_cert_error_string(v));
    else if (e) C.ERR_error_string_n(e, text, sizeof(text));
    else snprintf(text, sizeof(text), "the other side ended it");
    if (!c->err[0]) snprintf(c->err, sizeof(c->err), "%s: %s", what, text);
    return false;
}

/* What an SSL_ call that didn't finish waits for; false: it failed */
static bool again(LynConn *c, int rc, const char *what) {
    int e = S.SSL_get_error(c->ssl, rc);
    if (e == 2) return ready(c, POLLIN);
    if (e == 3) return ready(c, POLLOUT);
    return ssl_failed(c, what);
}

bool lyn_conn_tls(LynConn *c, const char *host, const char *ca_file, bool verify, char *why, size_t cap) {
    if (!lyn_tls_there(why, cap)) return false;
    if (c->ssl || lyn_conn_pending(c)) { snprintf(why, cap, "the other side sent something before TLS began"); return false; }
    C.ERR_clear_error();
    struct in6_addr a6;
    struct in_addr a4;
    bool is_ip = inet_pton(AF_INET, host, &a4) == 1 || inet_pton(AF_INET6, host, &a6) == 1, ok = false;
    c->ctx = S.SSL_CTX_new(S.TLS_client_method());
    if (!c->ctx) { ssl_failed(c, "TLS"); goto out; }
    S.SSL_CTX_ctrl(c->ctx, 123, 0x0303, NULL); /* TLS 1.2 at least */
    if (verify) {
        if (ca_file && *ca_file) {
            if (S.SSL_CTX_load_verify_locations(c->ctx, ca_file, NULL) != 1) { snprintf(c->err, sizeof(c->err), "%.200s has no certificate that can be read", ca_file); goto out; }
        } else {
            S.SSL_CTX_set_default_verify_paths(c->ctx); /* also SSL_CERT_FILE */
#ifdef __APPLE__
            if (!getenv("SSL_CERT_FILE")) S.SSL_CTX_load_verify_locations(c->ctx, "/etc/ssl/cert.pem", NULL);
#endif
        }
    }
    S.SSL_CTX_set_verify(c->ctx, verify ? 1 : 0, NULL);
    c->ssl = S.SSL_new(c->ctx);
    if (!c->ssl || S.SSL_set_fd(c->ssl, c->fd) != 1) { ssl_failed(c, "TLS"); goto out; }
    if (!is_ip) S.SSL_ctrl(c->ssl, 55, 0, (void *)(uintptr_t)host); /* the name for a server with more than one */
    if (verify && (is_ip ? C.X509_VERIFY_PARAM_set1_ip_asc(S.SSL_get0_param(c->ssl), host) : S.SSL_set1_host(c->ssl, host)) != 1) { ssl_failed(c, "TLS"); goto out; }
    for (;;) {
        C.ERR_clear_error();
        int rc = S.SSL_connect(c->ssl);
        if (rc == 1) { ok = true; break; }
        if (!again(c, rc, "TLS")) break;
    }
out:
    if (!ok) {
        snprintf(why, cap, "%.100s: %s", host, c->err);
        if (c->ssl) S.SSL_free(c->ssl);
        c->ssl = NULL;
    }
    return ok;
}

void lyn_conn_limit(LynConn *c, int ms) { c->until = ms_now() + ms; }
bool lyn_conn_is_late(const LynConn *c) { return c->until <= ms_now(); }

static ssize_t raw_read(LynConn *c, void *buf, size_t cap) {
    for (;;) {
        if (c->ssl) {
            C.ERR_clear_error();
            int n = S.SSL_read(c->ssl, buf, cap > 1 << 20 ? 1 << 20 : (int)cap);
            if (n > 0) return n;
            if (S.SSL_get_error(c->ssl, n) == 6) return 0; /* it said that this was all */
            if (!again(c, n, "TLS")) return -1;
        } else {
            ssize_t n = recv(c->fd, buf, cap, 0);
            if (n >= 0) return n;
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) { failed(c, strerror(errno)); return -1; }
            if (!ready(c, POLLIN)) return -1;
        }
    }
}

static ssize_t fill(LynConn *c) {
    ssize_t n = raw_read(c, c->in, sizeof(c->in));
    c->at = 0;
    c->end = n > 0 ? (size_t)n : 0;
    return n;
}

ssize_t lyn_conn_read(LynConn *c, void *buf, size_t cap) {
    if (!cap) return 0;
    if (c->at == c->end) {
        if (cap >= sizeof(c->in)) return raw_read(c, buf, cap);
        ssize_t n = fill(c);
        if (n <= 0) return n;
    }
    size_t n = c->end - c->at < cap ? c->end - c->at : cap;
    memcpy(buf, c->in + c->at, n);
    c->at += n;
    return (ssize_t)n;
}

bool lyn_conn_read_all(LynConn *c, void *buf, size_t n) {
    for (size_t got = 0; got < n;) {
        ssize_t r = lyn_conn_read(c, (char *)buf + got, n - got);
        if (r <= 0) return failed(c, "the other side hung up");
        got += (size_t)r;
    }
    return true;
}

bool lyn_conn_line(LynConn *c, char *line, size_t cap) {
    for (size_t n = 0; n + 1 < cap;) {
        if (c->at == c->end && fill(c) <= 0) return failed(c, "the other side hung up");
        line[n] = (char)c->in[c->at++];
        if (line[n++] == '\n') { line[n] = '\0'; return true; }
    }
    return failed(c, "a line that is too long came");
}

bool lyn_conn_write(LynConn *c, const void *data, size_t n) {
    const char *d = (const char *)data;
    while (n) {
        if (c->ssl) {
            C.ERR_clear_error();
            int w = S.SSL_write(c->ssl, d, n > 1 << 14 ? 1 << 14 : (int)n);
            if (w > 0) { d += w; n -= (size_t)w; continue; }
            if (!again(c, w, "TLS")) return false;
        } else {
            ssize_t w = send(c->fd, d, n, 0);
            if (w >= 0) { d += w; n -= (size_t)w; continue; }
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) return failed(c, strerror(errno));
            if (!ready(c, POLLOUT)) return false;
        }
    }
    return true;
}

bool lyn_conn_pending(const LynConn *c) { return c->at < c->end || (c->ssl && S.SSL_pending(c->ssl) > 0); }
bool lyn_conn_is_tls(const LynConn *c) { return c->ssl != NULL; }
const char *lyn_conn_error(const LynConn *c) { return c->err; }
int lyn_conn_fd(const LynConn *c) { return c->fd; }

int lyn_conn_wait(LynConn *c, int ms) {
    if (lyn_conn_pending(c)) return 1;
    struct pollfd p = {c->fd, POLLIN, 0};
    int n = poll(&p, 1, ms);
    return n < 0 ? (errno == EINTR ? 0 : -1) : n;
}

bool lyn_conn_is_near(const LynConn *c) {
    struct sockaddr_storage ss;
    socklen_t n = sizeof(ss);
    return getpeername(c->fd, (struct sockaddr *)&ss, &n) == 0 && lyn_address_is_private((struct sockaddr *)&ss);
}

void lyn_conn_close(LynConn *c) {
    if (!c) return;
    if (c->ssl) { S.SSL_shutdown(c->ssl); S.SSL_free(c->ssl); }
    if (c->ctx) S.SSL_CTX_free(c->ctx);
    close(c->fd);
    free(c);
}

size_t lyn_rsa_encrypt(const char *pem, const uint8_t *data, size_t n, uint8_t *out, size_t cap) {
    if (!lyn_tls_there(NULL, 0)) return 0;
    void *bio = C.BIO_new_mem_buf(pem, -1), *key = bio ? C.PEM_read_bio_PUBKEY(bio, NULL, NULL, NULL) : NULL, *ctx = key ? C.EVP_PKEY_CTX_new(key, NULL) : NULL;
    size_t len = cap;
    if (!ctx || C.EVP_PKEY_encrypt_init(ctx) != 1 || C.EVP_PKEY_CTX_set_rsa_padding(ctx, 4) != 1 || C.EVP_PKEY_encrypt(ctx, out, &len, data, n) != 1) len = 0;
    if (ctx) C.EVP_PKEY_CTX_free(ctx);
    if (key) C.EVP_PKEY_free(key);
    if (bio) C.BIO_free(bio);
    return len;
}
