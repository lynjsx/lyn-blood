/* What a visitor sends with a form: `file: Upload` in a function with @route (sdk/lyn/services.blood). The bytes stay with the
 * request, which lets them go when its answer is there, however the function ended; storage/ has what the function stores. */
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "lyn_blood.h"
#include "lyn_crypto.h"
#include "lyn_http.h"
#include "lyn_runtime.h"
#include "lyn_services.h"
#include "../testing/kinds.h"

#include <stdio.h>
#include <stdlib.h>

static const LynVal *data_of(const LynVal *file) { const LynVal *d = lyn_obj_get(file, "data"); return d && d->type == LYN_STR ? d : NULL; }

/* The files of a form's field as the function gets them, each with its place among the files of the request. many: all of
 * them, also those of a field "photos[]"; else the first, or NULL when there is none */
LynVal *lyn_upload_args(const LynReqCtx *rc, const char *field, bool many) {
    LynVal *all = many ? lyn_arr() : NULL;
    const LynVal *files = rc ? lyn_obj_get(rc->req, "files") : NULL;
    const size_t n = strlen(field);
    for (size_t i = 0; i < lyn_arr_len(files); i++) {
        const LynVal *f = lyn_arr_get(files, i), *d = data_of(f);
        const char *of = lyn_obj_get_str(f, "field", "");
        if (!d || strncmp(of, field, n) != 0 || !(of[n] == '\0' || (many && strcmp(of + n, "[]") == 0))) continue;
        LynVal *v = lyn_obj();
        lyn_obj_set_str(v, "name", lyn_obj_get_str(f, "filename", "file"));
        lyn_obj_set_str(v, "kind", lyn_kind_of((const uint8_t *)d->u.s.ptr, d->u.s.len));
        lyn_obj_set_int(v, "size", (int64_t)d->u.s.len);
        lyn_obj_set_int(v, "at", (int64_t)i);
        if (!many) return v;
        lyn_arr_push(all, v);
    }
    return all;
}

/* 110 the bytes, 111 stored in a folder under a name of our own, 112 stored where the function says, 113 the ending */
LynServed lyn_serve_upload(LynReqCtx *rc, uint32_t what, const LynVal *a, LynBuf *out, char *why, size_t cap) {
    const int64_t at = lyn_as_int(lyn_arr_get(a, 0), -1);
    const LynVal *f = at < 0 || !rc ? NULL : lyn_arr_get(lyn_obj_get(rc->req, "files"), (size_t)at), *d = data_of(f);
    if (!d) { snprintf(why, cap, "This file is gone: it is there until the form has its answer, so store it before that"); return LYN_DENIED; }
    if (what == 110) { lynbuf_append(out, d->u.s.ptr, d->u.s.len); return LYN_GIVEN; }
    char ending[12], path[1200];
    lyn_kind_ending(lyn_kind_of((const uint8_t *)d->u.s.ptr, d->u.s.len), lyn_obj_get_str(f, "filename", ""), ending);
    if (what == 113) { lynbuf_appendf(out, "%s", ending); return LYN_GIVEN; }
    const char *to = lyn_as_str(lyn_arr_get(a, 1), "");
    if (strlen(to) > 1000) { snprintf(why, cap, "This path is too long to store a file at"); return LYN_DENIED; }
    if (what == 111) {
        char *hex = lyn_random_hex(16);
        while (*to == '/') to++;
        size_t n = strlen(to);
        while (n && to[n - 1] == '/') n--;
        snprintf(path, sizeof(path), "%.*s%s%s.%s", (int)n, to, n ? "/" : "", hex, ending);
        free(hex);
    } else snprintf(path, sizeof(path), "%s", to);
    if (!storage_put(path, d->u.s.ptr, d->u.s.len)) { snprintf(why, cap, "The file can't be stored as %.300s: a path has names and / in it, and stays in storage/", path); return LYN_DENIED; }
    lynbuf_appendf(out, "%s", path);
    return LYN_GIVEN;
}
