/* What an app asks for with Db, Page, Auth and so on (lyn_services.h). The numbers are those of sdk/lyn/services.blood. */
#include "lyn_crypto.h"
#include "lyn_services.h"
#include "lyn_auth.h"
#include "lyn_batteries.h"
#include "lyn_core.h"
#include "lyn_db.h"
#include "lyn_http.h"
#include "lyn_middleware.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *text(const LynVal *a, size_t i) { return lyn_as_str(lyn_arr_get(a, i), ""); }
static int64_t number(const LynVal *a, size_t i) { return lyn_as_int(lyn_arr_get(a, i), 0); }

/* A BLOB is a Vec<u8> in Blood, and that is a list of numbers */
static bool has_bytes(const LynVal *v) {
    if (v->type == LYN_STR) return v->own & LYN_BYTES;
    for (size_t i = 0; v->type == LYN_ARR && i < v->u.a.len; i++) if (has_bytes(v->u.a.items[i])) return true;
    for (size_t i = 0; v->type == LYN_OBJ && i < v->u.o.len; i++) if (has_bytes(v->u.o.entries[i].val)) return true;
    return false;
}
static void put(LynBuf *out, const LynVal *v) {
    if (v && has_bytes(v)) {
        lynbuf_putc(out, v->type == LYN_OBJ ? '{' : '[');
        if (v->type == LYN_STR) {
            lynbuf_reserve(out, v->u.s.len * 4 + 1);
            for (size_t i = 0; i < v->u.s.len; i++) {
                const unsigned c = (unsigned char)v->u.s.ptr[i];
                if (i) lynbuf_putc(out, ',');
                if (c > 99) lynbuf_putc(out, (char)('0' + c / 100));
                if (c > 9) lynbuf_putc(out, (char)('0' + c / 10 % 10));
                lynbuf_putc(out, (char)('0' + c % 10));
            }
        }
        for (size_t i = 0; v->type == LYN_ARR && i < v->u.a.len; i++) { if (i) lynbuf_putc(out, ','); put(out, v->u.a.items[i]); }
        for (size_t i = 0; v->type == LYN_OBJ && i < v->u.o.len; i++) {
            LynVal *name = lyn_str(v->u.o.entries[i].key);
            if (i) lynbuf_putc(out, ',');
            put(out, name);
            lynbuf_putc(out, ':');
            put(out, v->u.o.entries[i].val);
            lyn_free(name);
        }
        lynbuf_putc(out, v->type == LYN_OBJ ? '}' : ']');
        return;
    }
    char *s = v ? lyn_json_stringify(v) : lyn_strdup("null");
    lynbuf_append(out, s, strlen(s));
    free(s);
}
static void put_text(LynBuf *out, const char *s) { LynVal *v = lyn_str(s ? s : ""); put(out, v); lyn_free(v); }
static void put_bool(LynBuf *out, bool yes) { lynbuf_appendf(out, yes ? "true" : "false"); }

static LynServed denied(const LynDb *db, char *why, size_t cap) {
    snprintf(why, cap, "%s", !db ? "There is no database" : db->last_err[0] ? db->last_err : "The database didn't take this");
    return LYN_DENIED;
}

/* The values of a statement; bytes come as {"bytes":"<hex>"} */
static LynVal *values_of(const LynVal *given) {
    LynVal *own = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(given); i++) {
        const LynVal *v = lyn_arr_get(given, i);
        if (v->type != LYN_OBJ) { lyn_arr_push(own, lyn_clone(v)); continue; }
        const char *hex = lyn_obj_get_str(v, "bytes", "");
        size_t n = strlen(hex) / 2;
        uint8_t *b = (uint8_t *)malloc(n + 1);
        if (!b) abort();
        if (!lyn_hex_decode(hex, b, n + 1, &n)) n = 0;
        lyn_arr_push(own, lyn_bytes((const char *)b, n));
        free(b);
    }
    return own;
}
static bool adds_a_row(const char *sql) {
    for (; *sql; sql++) if (((*sql | 32) == 'i' && lyn_strncasecmp(sql, "INSERT", 6) == 0) || ((*sql | 32) == 'r' && lyn_strncasecmp(sql, "REPLACE", 7) == 0)) return true;
    return false;
}

static LynServed ask_db(LynDb *db, uint32_t what, const LynVal *a, LynBuf *out, char *why, size_t cap) {
    if (!db) return denied(db, why, cap);
    if (what == 12 || what == 13 || what == 14) {
        if (what == 12 ? lyn_db_begin(db) : what == 13 ? lyn_db_commit(db) : lyn_db_rollback(db)) return LYN_GIVEN;
        return denied(db, why, cap);
    }
    LynVal *values = lyn_arr_len(lyn_arr_get(a, 1)) ? values_of(lyn_arr_get(a, 1)) : NULL;
    if (what == 11) {
        int64_t n = lyn_db_exec(db, text(a, 0), values); /* without values it may be several statements */
        lyn_free(values);
        if (n < 0) return denied(db, why, cap);
        lynbuf_appendf(out, "[%lld,%lld]", (long long)n, adds_a_row(text(a, 0)) ? (long long)lyn_db_last_insert_id(db) : 0LL);
        return LYN_GIVEN;
    }
    LynVal *rows = lyn_db_try(db, text(a, 0), values);
    lyn_free(values);
    if (!rows) return denied(db, why, cap);
    const LynVal *top = lyn_arr_get(rows, 0);
    if (what != 16 && top && top->type == LYN_OBJ && top->u.o.len == 1) { /* one column: as plain values, too, for a Vec<u64> */
        lynbuf_appendf(out, "1[");
        for (size_t i = 0; i < (what == 10 ? lyn_arr_len(rows) : 1); i++) {
            const LynVal *row = lyn_arr_get(rows, i);
            if (i) lynbuf_appendf(out, ",");
            put(out, row->u.o.entries[0].val);
        }
        lynbuf_appendf(out, "]\n");
    }
    if (what == 10) put(out, rows);
    else {
        const LynVal *row = lyn_arr_get(rows, 0);
        lynbuf_appendf(out, "[");
        if (row && what == 15) put(out, row);
        if (row && what == 16 && row->type == LYN_OBJ && row->u.o.len) put(out, row->u.o.entries[0].val);
        lynbuf_appendf(out, "]");
    }
    lyn_free(rows);
    return LYN_GIVEN;
}

LynServed lyn_serve_app(LynReqCtx *rc, uint32_t what, const LynVal *a, LynBuf *out, char *why, size_t cap) {
    if (what >= 10 && what < 20) return ask_db(rc && rc->app ? rc->app->db : NULL, what, a, out, why, cap);
    if (what >= 110 && what < 120) return lyn_serve_upload(rc, what, a, out, why, cap);
    switch (what) {
        case 20: Page_title(text(a, 0)); break;
        case 21: Page_status((int)number(a, 0)); break;
        case 22:
            if (rc && lyn_page_redirect(&rc->page, text(a, 0), 302, false)) return LYN_LEFT;
            snprintf(why, cap, "Page.redirect goes to an address of this site, as \"/tickets\"");
            return LYN_DENIED;
        case 23: Page_notFound(); return LYN_LEFT;
        case 24: {
            LynBuf b;
            lynbuf_init(&b);
            lynbuf_appendf(&b, "<meta name=\"description\" content=\"");
            for (const char *p = text(a, 0); *p; p++) {
                if (*p == '"') lynbuf_appendf(&b, "&quot;");
                else if (*p == '<') lynbuf_appendf(&b, "&lt;");
                else if (*p == '&') lynbuf_appendf(&b, "&amp;");
                else lynbuf_append(&b, p, 1);
            }
            lynbuf_appendf(&b, "\">");
            Page_head(b.data);
            lynbuf_free(&b);
            break;
        }
        case 25: Page_stylesheet(text(a, 0)); break;
        case 30: put_text(out, req_param(text(a, 0))); break;
        case 31: put_text(out, req_query(text(a, 0))); break;
        case 32: put_text(out, req_header(text(a, 0))); break;
        case 33: put_text(out, req_method()); break;
        case 34: put_text(out, req_path()); break;
        case 35: put_text(out, rc ? lyn_obj_get_str(rc->req, "ip", "") : ""); break;
        case 36: req_set(text(a, 0), lyn_arr_get(a, 1)); break;
        case 37: put(out, req_get(text(a, 0))); break; /* (the request lets it go) */
        case 40: put(out, auth_user()); break;
        case 41: { LynVal *u = lyn_obj(); lyn_obj_set_int(u, "id", number(a, 0)); put_bool(out, auth_login(u)); lyn_free(u); break; }
        case 42: auth_logout(); break;
        case 43: put_bool(out, is_allowed(text(a, 0))); break;
        case 44: put_text(out, auth_hash(text(a, 0))); break;
        case 45: put_bool(out, auth_verify(text(a, 0), *text(a, 1) ? text(a, 1) : NULL)); break;
        case 46: { char id[40]; snprintf(id, sizeof(id), "%lld", (long long)number(a, 0)); auth_end_sessions(id); break; }
        case 47: {
            LynPermissions *perms = rc && rc->app ? rc->app->perms : NULL;
            if (!perms) break;
            if (strcmp(text(a, 0), "permission") == 0) lyn_perms_define_perm(perms, text(a, 1), text(a, 2), text(a, 3));
            else if (strcmp(text(a, 0), "deny") == 0) lyn_perms_deny_role(perms, text(a, 1), text(a, 2));
            else { lyn_perms_define_role(perms, text(a, 1), ""); lyn_perms_grant_role(perms, text(a, 1), text(a, 2)); }
            break;
        }
        case 48: put_bool(out, auth_user() != NULL); break;
        case 49: { const int64_t n = number(a, 0); char *s = lyn_random_hex((size_t)(n < 1 ? 1 : n > 64 ? 64 : n)); put_text(out, s); free(s); break; }
        case 50: put(out, session_get(text(a, 0))); break;
        case 51: session_set(text(a, 0), lyn_clone(lyn_arr_get(a, 1))); break;
        case 52: session_del(text(a, 0)); break;
        case 60: put(out, cache_get(text(a, 0))); break;
        case 61: put_bool(out, cache_set(text(a, 0), lyn_arr_get(a, 1), (int)number(a, 2))); break;
        case 62: put_bool(out, cache_del(text(a, 0))); break;
        case 63: lynbuf_appendf(out, "%lld", (long long)cache_increment(text(a, 0), number(a, 1), (int)number(a, 2))); break;
        case 70: put_bool(out, mail_send(text(a, 0), text(a, 1), text(a, 2))); break;
        case 80: { const LynVal *v = lyn_arr_get(a, 1); put_bool(out, v && v->type == LYN_STR && storage_put(text(a, 0), v->u.s.ptr, v->u.s.len)); break; }
        case 81: {
            size_t n = 0;
            const char *s = storage_get(text(a, 0), &n); /* (the request lets it go) */
            if (!s) { put(out, NULL); break; }
            LynVal *v = lyn_strn(s, n);
            put(out, v);
            lyn_free(v);
            break;
        }
        case 82: put_bool(out, storage_del(text(a, 0))); break;
        case 83: put_text(out, storage_url(text(a, 0), (int)number(a, 1))); break;
        case 94: {
            const char *who = text(a, 1);
            if (strcmp(who, "public") && strcmp(who, "auth") && strcmp(who, "owner") && (strncmp(who, "role:", 5) || !who[5])) {
                snprintf(why, cap, "Live.allow: who may follow is \"public\", \"auth\", \"owner\" or \"role:...\"");
                return LYN_DENIED;
            }
            live_allow(text(a, 0), who);
            break;
        }
        case 95: {
            char owner[32];
            snprintf(owner, sizeof(owner), "%lld", (long long)number(a, 2));
            lynbuf_appendf(out, "%lld", (long long)queue_push(text(a, 0), lyn_arr_get(a, 1), 0, lyn_arr_len(a) > 2 ? owner : NULL));
            break;
        }
        case 96: lynbuf_appendf(out, "%lld", (long long)(rc ? rc->live_from : 0)); break;
        case 97: { LynVal *none = lyn_null(); live_emit(text(a, 0), none); lyn_free(none); break; }
        case 98: fprintf(stderr, "%s\n", text(a, 0)); break;
        case 99: put_text(out, env_get(text(a, 0))); break;
        case 101: lynbuf_appendf(out, "%d", res_status()); break;
        case 102: put_text(out, res_header(text(a, 0))); break;
        case 103: res_set_header(text(a, 0), text(a, 1)); break;
        case 104: { size_t n = 0; const char *s = res_body(&n); LynVal *v = lyn_strn(s, n); put(out, v); lyn_free(v); break; }
        case 105: {
            const LynVal *v = lyn_arr_get(a, 0);
            const int64_t status = number(a, 2);
            if (status < 200 || status > 599) { snprintf(why, cap, "Response.send needs a status from 200 to 599, here is %lld", (long long)status); return LYN_DENIED; }
            Page_raw((int)status, text(a, 1), v && v->type == LYN_STR ? v->u.s.ptr : "", v && v->type == LYN_STR ? v->u.s.len : 0);
            return LYN_LEFT;
        }
        default: snprintf(why, cap, "The server doesn't know this (%u)", (unsigned)what); return LYN_DENIED;
    }
    return LYN_GIVEN;
}
