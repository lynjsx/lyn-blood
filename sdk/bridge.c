/* Between an app, which is a library made of Blood, and Lyn's server, which has loaded it. The server gives a table of its
 * functions, and takes a function that ends a call which can't go on: see server/lyn_blood.c. */
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>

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
