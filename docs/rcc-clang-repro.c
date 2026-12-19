/*
 * rcc built with clang rejects its own IR for these functions ("generated IR does not verify",
 * V0102 block has no terminator); rcc built with gcc compiles them. Reproduce with:
 *   make -C vendor/rcc CC=clang && vendor/rcc/build/rcc -c docs/rcc-clang-repro.c -o /dev/null
 */
#include <stdlib.h>
#include <string.h>

static int flag;

void a_value_and_chain(void) {
    const char *s = getenv("X");
    flag = s && *s && *s != '0';
}

int b_return_and(long n1, long n2, const char *p, const char *q) {
    return n1 == n2 && memcmp(p, q, (size_t)n1) == 0;
}
