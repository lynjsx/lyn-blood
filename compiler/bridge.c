/* Between the compiler, which is Blood, and the program around it: what it answers goes to the function that was given */
#include <stddef.h>
#include <stdint.h>
static void (*out)(const uint8_t *, size_t);
void lynbc_to(uint64_t f) { out = (void (*)(const uint8_t *, size_t))(uintptr_t)f; }
void lynbc_give(const uint8_t *p, size_t n) { if (out) out(p, n); }
