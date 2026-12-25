#ifndef LYN_MAIL_H
#define LYN_MAIL_H

/* Mails with HTML, files and more than one recipient (docs/mail.md).
 *
 *     mail_message(.to = mail_address("Ann", email), .subject = "Your order", .text = "It is ready.", .html = "<p>It is ready.</p>",
 *                  .files = lyn_arr1(mail_file("bill.pdf", "application/pdf", pdf, len)));
 *     mail_later(.to = email, .subject = "Welcome", .text = "Hello");      // by the queue */

#include "lyn_val.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char   *to;            /* one: "ann@example.com" or "Ann <ann@example.com>" */
    const char   *subject;
    const char   *text;
    const char   *html;          /* with text too, the reader's program chooses */
    const char   *from;          /* NULL: MAIL_FROM */
    const char   *reply_to;
    const LynVal *to_all, *cc, *bcc; /* lists of more recipients; the others don't see those of bcc */
    const LynVal *files;         /* a list of mail_file(...) */
    const LynVal *headers;       /* {"List-Unsubscribe": "<https://...>"} */
} LynMail;

bool        mail_message(LynMail m);                             /* false: it wasn't sent, and the log says why */
int64_t     mail_later(LynMail m);                               /* the number of its job, or -1 */
const char *mail_address(const char *name, const char *email);   /* "Ann <ann@example.com>", whatever stands in the name; "" when email is none */
LynVal     *mail_file(const char *name, const char *type, const void *data, size_t len);

/* As a message is handed to a server, without the bcc; *to_all: the addresses it goes to. NULL with why. Free both */
char *lyn_mail_format(const LynMail *m, LynVal **to_all, char *why, size_t cap);

#ifdef __cplusplus
}
#endif

#ifndef __cplusplus
#define mail_message(...) mail_message((LynMail){__VA_ARGS__})
#define mail_later(...)   mail_later((LynMail){__VA_ARGS__})
#endif

#endif
