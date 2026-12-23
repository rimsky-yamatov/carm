/*
 * carm runtime: interface between generated code and the platform.
 *
 * The compiler's IR only depends on the functions below. The Raicho executable linker
 * provides rt_write / rt_exit by itself ("builtin" linker); with every other linker the
 * runtime library (libcarmrt.a, built by rcc from runtime/src) provides them, one
 * platform_<os>.c per operating system.
 */
#ifndef CARM_RT_H
#define CARM_RT_H

#include <stdint.h>

/* Write len bytes to file descriptor fd (1 = stdout, 2 = stderr). Returns the number of
 * bytes written, or -1 on error. */
int64_t rt_write(int64_t fd, const void *buf, int64_t len);

/* Terminate the process immediately. Does not return. */
int64_t rt_exit(int64_t code);

#endif
