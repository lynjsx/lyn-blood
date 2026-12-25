/* The letters and numbers of code, addresses, headers and JSON: the same in every language of the computer.
 *
 * After setlocale(LC_ALL, "") in an app, isalnum() of <ctype.h> takes the parts of a character for letters or spaces, tolower() changes
 * them, and strtod() and "%g" want a comma in a number. A .c file of the server includes this instead of <ctype.h>. */
#pragma once
#include <ctype.h>
#include <stdlib.h>
#include <time.h>

#undef isalpha
#undef isdigit
#undef isalnum
#undef isupper
#undef islower
#undef isspace
#undef isxdigit
#undef isprint
#undef isgraph
#undef ispunct
#undef iscntrl
#undef tolower
#undef toupper
#undef strtod
#define isupper(c)  lyn_is_upper(c)
#define islower(c)  lyn_is_lower(c)
#define isalpha(c)  lyn_is_alpha(c)
#define isdigit(c)  lyn_is_digit(c)
#define isalnum(c)  lyn_is_alnum(c)
#define isspace(c)  lyn_is_space(c)
#define isxdigit(c) lyn_is_xdigit(c)
#define isgraph(c)  lyn_is_graph(c)
#define isprint(c)  lyn_is_print(c)
#define ispunct(c)  lyn_is_punct(c)
#define iscntrl(c)  lyn_is_cntrl(c)
#define tolower(c)  lyn_to_lower(c)
#define toupper(c)  lyn_to_upper(c)
#define strtod(s, end) lyn_strtod(s, end)

static inline int lyn_is_upper(int c)  { return c >= 'A' && c <= 'Z'; }
static inline int lyn_is_lower(int c)  { return c >= 'a' && c <= 'z'; }
static inline int lyn_is_alpha(int c)  { return lyn_is_upper(c) || lyn_is_lower(c); }
static inline int lyn_is_digit(int c)  { return c >= '0' && c <= '9'; }
static inline int lyn_is_alnum(int c)  { return lyn_is_alpha(c) || lyn_is_digit(c); }
static inline int lyn_is_space(int c)  { return c == ' ' || (c >= '\t' && c <= '\r'); }
static inline int lyn_is_xdigit(int c) { return lyn_is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static inline int lyn_is_graph(int c)  { return c > ' ' && c < 127; }
static inline int lyn_is_print(int c)  { return c >= ' ' && c < 127; }
static inline int lyn_is_punct(int c)  { return lyn_is_graph(c) && !lyn_is_alnum(c); }
static inline int lyn_is_cntrl(int c)  { return (c >= 0 && c < ' ') || c == 127; }
static inline int lyn_to_lower(int c)  { return lyn_is_upper(c) ? c + 32 : c; }
static inline int lyn_to_upper(int c)  { return lyn_is_lower(c) ? c - 32 : c; }

/* In lyn_val.c. A number has a point */
double lyn_strtod(const char *s, char **end);
void   lyn_print_double(char *out, size_t cap, int digits, double d); /* "%.*g" */
void   lyn_mail_date(const struct tm *t, char *out, size_t cap);      /* Fri, 25 Dec 2026 07:00:00 +0000, with English names */
