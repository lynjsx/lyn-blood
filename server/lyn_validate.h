#ifndef LYN_VALIDATE_H
#define LYN_VALIDATE_H

/* Checking what came in (docs/validation.md) */

#include "lyn_val.h"
#include "lyn_db.h"

#ifdef __cplusplus
extern "C" {
#endif

/* rules is an object: { field: "required|min:3|max:50|email" }; a field may be "address.city" or "items.*.qty".
 * {valid: bool, errors: {field: [text, ...]}, values: {field: value}}: values has the fields with a rule and no others.
 * A rule that doesn't exist is an error of the field: nothing passes by a spelling mistake. */
LynVal *lyn_validate(const LynVal *data, const LynVal *rules);
/* The same; unique: and exists: look in db */
LynVal *lyn_validate_in(LynDb *db, const LynVal *data, const LynVal *rules);

/* lyn_rules("email", "required|email", "name", "required|max:40") */
LynVal *lyn_rules(const char *field, ...);
/* In a server function or an endpoint: the checked values, or NULL. Then the visitor gets 422 with what is wrong: write return after it */
LynVal *req_validate(const LynVal *data, const LynVal *rules);

#ifdef __cplusplus
}
#endif

/* The end of the list is written here, not in the app */
#define lyn_rules(...) lyn_rules(__VA_ARGS__, (const char *)NULL)

#endif
