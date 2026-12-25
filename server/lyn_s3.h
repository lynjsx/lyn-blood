#ifndef LYN_S3_H
#define LYN_S3_H

/* Files in a store that speaks S3: Amazon, Cloudflare R2, MinIO. An app calls storage_put and the others (docs/storage.md)
 * with STORAGE_DRIVER=s3. */

#include "lyn_auth.h"
#include "lyn_val.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *bucket, *region, *key, *secret;
    const char *endpoint;    /* "https://<account>.r2.cloudflarestorage.com"; "": Amazon's in this region */
    const char *public_url;  /* where everybody can read them, or "" */
    const char *ca_file;     /* or NULL */
    bool        host_style;  /* the bucket in the host's name instead of the path */
} LynS3;

/* S3_BUCKET, S3_REGION, S3_ACCESS_KEY, S3_SECRET_KEY, S3_ENDPOINT, S3_PUBLIC_URL; false with why */
bool lyn_s3_settings(const LynEnv *env, LynS3 *s, char *why, size_t cap);

/* path: "exports/a.csv". The status of the answer, 0 without one; why says more. *out, *len: what GET brought (free it) */
int  lyn_s3_call(const LynS3 *s, const char *method, const char *path, const char *query, const char *type, const void *data, size_t n, char **out, size_t *len, char *why, size_t cap);
/* The paths that begin with prefix, sorted; NULL: it failed */
LynVal *lyn_s3_list(const LynS3 *s, const char *prefix, char *why, size_t cap);
/* An address that works for so long without a key; now 0: the clock. Free it; NULL: the path can't be one */
char *lyn_s3_link(const LynS3 *s, const char *method, const char *path, int seconds, int64_t now);
/* Its address without a signature */
char *lyn_s3_url(const LynS3 *s, const char *path);

#ifdef __cplusplus
}
#endif

#endif
