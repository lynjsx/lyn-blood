#ifndef LYN_SHARE_H
#define LYN_SHARE_H

/* Live events for more than one process (LIVE_STORE in .env): through the app's database, Redis, or a Mercure hub. What
 * live_emit sends goes out on a thread of its own, so no request waits for it, and what any process sends comes into the memory
 * of each one that listens: pages, streams and Studio read it there as before (lyn_batteries.c). */

#include "lyn_auth.h"
#include "lyn_batteries.h"
#include "lyn_db.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What LIVE_STORE says: nothing for "memory" or when it isn't there. db: the app's; path: its file, or NULL for a server. false
 * with why. */
bool    lyn_share_open(LynLive *l, const LynEnv *env, LynDb *db, const char *path, char *why, size_t cap);
/* Events of all processes from here on; for one that has visitors */
void    lyn_share_listen(LynLive *l);
/* What is still to be sent goes out first, within a few seconds */
void    lyn_share_close(LynLive *l);
/* Sends an event, after the commit when a transaction is open */
void    lyn_share_emit(LynLive *l, const char *channel, const LynVal *payload);
/* {hub, token, hubUrl} for a page that may follow these channels (comma separated), or NULL without a hub */
LynVal *lyn_share_hub(LynLive *l, const char *channels);
/* One connection for these commands (each a list of texts); their answers (null for one that Redis refuses: why says it), or NULL
 * with why. url: redis://user:password@host:6379/0, or rediss:// with TLS. Without commands it only says whether the address can be read. */
LynVal *lyn_redis_ask(const char *url, const LynVal *commands, char *why, size_t cap);
/* HS256; free it */
char   *lyn_jwt(const LynVal *claims, const char *secret);

#ifdef __cplusplus
}
#endif

#endif
