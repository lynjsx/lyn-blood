#ifndef LYN_SERVICES_H
#define LYN_SERVICES_H

/* What the services of sdk/lyn/services.blood ask of the server: a number, and a JSON list */
#include "lyn_runtime.h"

typedef enum { LYN_GIVEN = 0, LYN_DENIED, LYN_LEFT } LynServed; /* LEFT: the answer is made, the function goes no further */
LynServed lyn_serve_app(LynReqCtx *rc, uint32_t what, const LynVal *args, LynBuf *out, char *why, size_t cap);
LynServed lyn_serve_upload(LynReqCtx *rc, uint32_t what, const LynVal *args, LynBuf *out, char *why, size_t cap); /* (lyn_upload.c) */
LynVal *lyn_upload_args(const LynReqCtx *rc, const char *field, bool many);

#endif
