#ifndef LYN_TEST_H
#define LYN_TEST_H

/* `lynb test` runs the procedures with @(test="...") in tests/ (docs/testing.md). sdk/test calls what is below.
 * Each has a process and a database of its own, in memory, with the migrations and @(boot) run. No socket is opened, no
 * mail is sent. What isn't as it should be ends the test, and says where. */

#include "lyn_eval.h"
#include "lyn_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A visitor with cookies. Each gives the status of the answer */
int     test_get(const char *address);
int     test_post(const char *address, const LynVal *json);                    /* JSON; NULL: an empty body */
int     test_send(const char *method, const char *address, const char *type, const void *body, size_t len);
int     test_upload(const char *address, const char *field, const char *filename, const char *type, const void *data, size_t len);
void    test_with(const char *header, const char *value);                      /* for the next request only */
LynVal *test_rpc(const char *function, const LynVal *args);                    /* a server function as the browser calls it: what it gives, or NULL when it failed */
void    test_as(const LynVal *account);                                        /* signed in as this row of the accounts ({"id": 1}: the rest comes from the table), or {"id": 1, "role": "admin"} without such a table */
void    test_as_guest(void);                                                   /* a new visitor */

/* The last answer */
const char *test_body(void);
const char *test_header(const char *name);
LynVal     *test_json(void);                                                   /* NULL when it is no JSON */

/* What else happened */
LynVal *test_mails(void);                                                      /* [{to, subject, body, ...}], the first one sent first */
LynVal *test_live(const char *channel);                                        /* what was sent to it so far */
int     test_jobs(void);                                                       /* does the jobs that wait, without waiting for .delay; how many failed */
void    test_task(const char *function);                                       /* runs an @Scheduled function */

/* A page, as somebody sees and uses it: its own scripts run in Node (18 or newer, on the PATH; nothing else is needed), and what
 * they ask for goes to this app, in this process. The visitor is the one of test_get and test_as, with the same cookies.
 * selector: as in CSS, with tags, #id, .class, [name=email], "form button", "ul > li". Each step waits until it can be done, 3 seconds at most */
#define page_open(address)         lyn_page_open(address, __FILE__, __LINE__)
#define page_click(selector)       lyn_page_click(selector, __FILE__, __LINE__)
#define page_click_text(text)      lyn_page_click_text(text, __FILE__, __LINE__)              /* the button, link or label that says this */
#define page_type(selector, text)  lyn_page_type(selector, text, __FILE__, __LINE__)          /* instead of what the field has */
#define page_choose(selector, option) lyn_page_choose(selector, option, __FILE__, __LINE__)   /* in a <select>, by value or text */
#define page_press(selector, key)  lyn_page_press(selector, key, __FILE__, __LINE__)          /* "Enter", "Escape", "ArrowDown" ... */
#define page_submit(selector)      lyn_page_submit(selector, __FILE__, __LINE__)              /* a form, or the one that a field is in */
#define page_attach(selector, filename, type, data, len) lyn_page_attach(selector, filename, type, data, len, __FILE__, __LINE__)
#define page_drag(from, to)        lyn_page_drag(from, to, __FILE__, __LINE__)
#define page_back()                lyn_page_back(__FILE__, __LINE__)
#define page_wait(ms)              lyn_page_wait(ms, __FILE__, __LINE__)
#define page_answer(address, status, type, body) lyn_page_answer(address, status, type, body, __FILE__, __LINE__) /* instead of another server, for all that begins so */
void    page_seconds(double most);                                             /* from now on a step waits this long until it can be done */
void    page_window(int number);                                               /* 1 (the first one) to 8: the steps after it are for this window */

#define page_see(text)             lyn_page_see(text, __FILE__, __LINE__)
#define page_not_see(text)         lyn_page_not_see(text, __FILE__, __LINE__)
#define page_see_in(selector, text) lyn_page_see_in(selector, text, __FILE__, __LINE__)
#define page_there(selector)       lyn_page_there(selector, __FILE__, __LINE__)
#define page_not_there(selector)   lyn_page_not_there(selector, __FILE__, __LINE__)
#define page_value(selector, value) lyn_page_value(selector, value, __FILE__, __LINE__)       /* what is in a field */
#define page_title(text)           lyn_page_title(text, __FILE__, __LINE__)
#define page_at(address)           lyn_page_at(address, __FILE__, __LINE__)                   /* what stands behind a ? counts only when yours has one */
#define page_status(want)          lyn_page_status(want, __FILE__, __LINE__)
#define page_no_errors()           lyn_page_no_errors(__FILE__, __LINE__)                     /* no script failed so far */
#define page_text()                lyn_page_text(__FILE__, __LINE__)                          /* these three give a string */
#define page_html()                lyn_page_html(__FILE__, __LINE__)
#define page_address()             lyn_page_address(__FILE__, __LINE__)

/* What has to be so */
#define test_status(want)          lyn_test_status(want, __FILE__, __LINE__)
#define test_see(text)             lyn_test_see(text, true, __FILE__, __LINE__)
bool lyn_test_shows(const char *body, bool page, const char *text); /* as lyn_test_see, for an answer that the caller kept */
#define test_not_see(text)         lyn_test_see(text, false, __FILE__, __LINE__)
#define test_redirect(address)     lyn_test_redirect(address, __FILE__, __LINE__)
#define test_check(so)             lyn_test_check(so, #so, __FILE__, __LINE__)
#define test_int(got, want)        lyn_test_int(got, want, #got, __FILE__, __LINE__)
#define test_str(got, want)        lyn_test_str(got, want, #got, __FILE__, __LINE__)
#define test_same(value, json)     lyn_test_same(value, json, #value, __FILE__, __LINE__)   /* test_same(test_json(), "{\"ok\":true}") */

/* Behind the names above */
void lyn_test_add(const char *name, void (*fn)(void), const char *file);
/* For a language whose tests are no functions of C: lyn_test_find names them once the app is there, with lyn_test_add(name, NULL,
 * file), in the same order each time (false: they can't be read, and it said why). lyn_test_run_case runs the one with this
 * number, from 1 on. */
struct LynApp;
extern bool (*lyn_test_find)(struct LynApp *app, const char *folder);
extern void (*lyn_test_run_case)(size_t number);
void lyn_test_status(int want, const char *file, int line);
void lyn_test_see(const char *text, bool there, const char *file, int line);
void lyn_test_redirect(const char *address, const char *file, int line);
void lyn_test_check(bool so, const char *what, const char *file, int line);
void lyn_test_int(int64_t got, int64_t want, const char *what, const char *file, int line);
void lyn_test_str(const char *got, const char *want, const char *what, const char *file, int line);
void lyn_test_same(const LynVal *got, const char *json, const char *what, const char *file, int line);

/* For a language with a type for a visitor: gives the cookies so far and goes on with these (NULL: none). Each has one owner */
LynVal *lyn_test_cookies(LynVal *instead);
void lyn_test_fail(const char *text, const char *file, int line);
const struct LynHttpResponse *lyn_test_last(void);                              /* the last answer (lyn_http.h); NULL: nothing was asked yet */

void lyn_page_open(const char *address, const char *file, int line);
void lyn_page_click(const char *selector, const char *file, int line);
void lyn_page_click_text(const char *text, const char *file, int line);
void lyn_page_type(const char *selector, const char *text, const char *file, int line);
void lyn_page_choose(const char *selector, const char *option, const char *file, int line);
void lyn_page_press(const char *selector, const char *key, const char *file, int line);
void lyn_page_submit(const char *selector, const char *file, int line);
void lyn_page_attach(const char *selector, const char *filename, const char *type, const void *data, size_t len, const char *file, int line);
void lyn_page_drag(const char *from, const char *to, const char *file, int line);
void lyn_page_back(const char *file, int line);
void lyn_page_wait(int ms, const char *file, int line);
void lyn_page_answer(const char *address, int status, const char *type, const char *body, const char *file, int line);
void lyn_page_see(const char *text, const char *file, int line);
void lyn_page_not_see(const char *text, const char *file, int line);
void lyn_page_see_in(const char *selector, const char *text, const char *file, int line);
void lyn_page_there(const char *selector, const char *file, int line);
void lyn_page_not_there(const char *selector, const char *file, int line);
void lyn_page_value(const char *selector, const char *value, const char *file, int line);
void lyn_page_title(const char *text, const char *file, int line);
void lyn_page_at(const char *address, const char *file, int line);
void lyn_page_status(int want, const char *file, int line);
void lyn_page_no_errors(const char *file, int line);
const char *lyn_page_text(const char *file, int line);
const char *lyn_page_html(const char *file, int line);
const char *lyn_page_address(const char *file, int line);
/* All of them: one step of runtime/testing/run.js, with its own names for what it needs. with is taken over. What it gives is text or NULL */
const char *lyn_page_step(const char *op, LynVal *with, const char *file, int line);

/* A request of the visitor, whose cookies go with it and are kept. headers: taken over, or NULL. lyn_http_resp_free(out) afterwards */
int lyn_test_ask(const char *method, const char *address, LynVal *headers, const void *body, size_t len, struct LynHttpResponse *out);
bool lyn_test_cookie_shown(const char *name);                                  /* may a script read it (no HttpOnly)? */
void lyn_test_set_cookie(const char *name, const char *value);                 /* as a script does; NULL: it is gone */

/* `lync test`: only those whose name or file has the word in it (NULL: all). 0 when all went well */
int  lyn_test_run(const char *dir, const char *word);
int  lyn_test_one(const char *dir, size_t index, int out); /* one of them, in this process */

#ifdef __cplusplus
}
#endif

#endif
