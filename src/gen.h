#ifndef CARM_GEN_H
#define CARM_GEN_H
#include <stddef.h>
#include <stdint.h>

#define CARM_VERSION "0.0.2"

/* Compiles Ruby source to Raicho IR text. Returns a malloc'd string, or NULL after
 * printing diagnostics to stderr. */
char *carm_compile(const char *path, const uint8_t *source, size_t len);

#endif
