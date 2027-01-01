/* Between an app, which is a library made of Blood, and Lyn's server, which has loaded it. The server gives a table of its
 * functions, and takes a function that ends a call which can't go on: see server/lyn_blood.c. */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef struct {
    void     (*out)(uint32_t what, const uint8_t *p, size_t n);
    uint64_t (*ask)(uint32_t what, const uint8_t *p, size_t n);
    void     (*answer)(uint8_t *p, size_t n);
    void     (*give_up)(void (*stop)(void));
} LynHost;
static LynHost host;

#ifdef LYN_APP /* (a program that only runs tests has no exports, and no such list) */
/* Blood's own trap does the same: it lets go what the frames of this call hold, and its export returns 0. Leaving with a
 * longjmp of our own would skip that list of frames; the next trap would then walk through memory that is something else. */
extern __thread void *__blood_export_jmp;
extern __thread int32_t __blood_trap_code;
extern void __blood_export_unwind(void *jump);
extern void _longjmp(jmp_buf, int) __attribute__((noreturn));
static void lyn_stop(void) {
    void *jump = __blood_export_jmp;
    if (!jump) __builtin_trap();
    __blood_export_jmp = 0;
    __blood_trap_code = 90;
    __blood_export_unwind(jump);
    _longjmp(*(jmp_buf *)jump, 1);
}
#else
static void lyn_stop(void) { __builtin_trap(); }
#endif

void lyn_set_host(uint64_t table) { host = *(const LynHost *)(uintptr_t)table; host.give_up(lyn_stop); }
void lyn_out(uint32_t what, const uint8_t *p, size_t n) { host.out(what, p, n); }
uint64_t lyn_ask(uint32_t what, const uint8_t *p, size_t n) { return host.ask(what, p, n); }
void lyn_answer(uint8_t *p, size_t n) { host.answer(p, n); }

/* For the clock (sdk/lyn/host.blood): nanoseconds, how far the local time is from UTC, in seconds, and a sleep. The signal with which the
 * server ends a call that takes too long ends the sleep with it. */
int64_t lyn_ticks(uint32_t wall) { struct timespec t; clock_gettime(wall ? CLOCK_REALTIME : CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec; }
int64_t lyn_zone(int64_t at) { time_t t = (time_t)at; struct tm tm; return localtime_r(&t, &tm) ? (int64_t)tm.tm_gmtoff : 0; }
void lyn_nap(int64_t ns) {
    struct timespec t = { (time_t)(ns / 1000000000), (long)(ns % 1000000000) };
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {}
}
