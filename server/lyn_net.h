#ifndef LYN_NET_H
#define LYN_NET_H

/* Connections to other servers: an HTTP API, a mail server, a database. One time limit for all of it, and TLS through the
 * OpenSSL 3 of this computer, which is loaded when the first connection needs it. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LynConn LynConn;

/* host: a name or an address; its port. ms: how long connecting may take, and with it all that follows until lyn_conn_limit.
 * public_only: only to an address of the internet, whatever the name says. NULL with why. */
LynConn *lyn_conn_open(const char *host, int port, int ms, bool public_only, char *why, size_t cap);
/* TLS from here on, with the server's certificate checked against the authorities of this computer (or ca_file) and against
 * host. ca_file may be NULL. verify false: neither is checked; only for a database whose address says so. */
bool     lyn_conn_tls(LynConn *c, const char *host, const char *ca_file, bool verify, char *why, size_t cap);
void     lyn_conn_limit(LynConn *c, int ms);                     /* starts the time anew */
bool     lyn_conn_is_late(const LynConn *c);                      /* the time is up */
void     lyn_conn_close(LynConn *c);

/* What is there, up to cap; 0: the end; -1: it failed or took too long */
ssize_t  lyn_conn_read(LynConn *c, void *buf, size_t cap);
bool     lyn_conn_read_all(LynConn *c, void *buf, size_t n);     /* exactly n */
bool     lyn_conn_line(LynConn *c, char *line, size_t cap);      /* up to and with \n; false: none in cap */
bool     lyn_conn_write(LynConn *c, const void *data, size_t n);
bool     lyn_conn_pending(const LynConn *c);                     /* something came that nobody has read */
bool     lyn_conn_is_tls(const LynConn *c);
bool     lyn_conn_is_near(const LynConn *c);                     /* to this computer or this network */
const char *lyn_conn_error(const LynConn *c);
int      lyn_conn_fd(const LynConn *c);
/* Waits up to ms for something to read: 1 there is, 0 nothing came, -1 the connection is gone */
int      lyn_conn_wait(LynConn *c, int ms);

/* Is it one of this computer, a private network, or none that the internet has? */
bool     lyn_address_is_private(const struct sockaddr *a);

/* Is there an OpenSSL here? false with why */
bool     lyn_tls_there(char *why, size_t cap);
/* data for the owner of the public key pem (PEM text): RSA with OAEP. The length in out, or 0 */
size_t   lyn_rsa_encrypt(const char *pem, const uint8_t *data, size_t n, uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
