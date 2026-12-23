#ifndef CARM_LINK_H
#define CARM_LINK_H
#include <stddef.h>

/* Everything a linker backend needs to turn carm's Raicho IR into an executable. */
typedef struct {
    const char *ir_path; /* Raicho IR text produced by carm */
    const char *out;     /* executable to write */
    const char *tmpdir;  /* scratch directory */
    const char *raicho;  /* raicho CLI */
    const char *rt_lib;  /* runtime archive (libcarmrt.a), or NULL */
    const char *rcc;     /* rcc, or NULL */
    const char *rt_ir;   /* directory with the runtime as Raicho IR (*.rchb) for the host target, or NULL */
    const char *rt_ir_win; /* the same for Windows, or NULL */
    int windows;         /* build a Windows executable (cross-compilation) */
    int needs_runtime;   /* the program uses functions from the runtime library */
    int verbose;
} link_ctx;

/* A way of producing the final executable. New backends (for example a Raicho/rcc linker that can
 * link C libraries itself) are added by writing one more entry in link.c's table. */
typedef struct {
    const char *name;
    const char *help;
    /* NULL when the backend can be used, otherwise the reason it cannot */
    const char *(*check)(const link_ctx *ctx);
    int (*run)(const link_ctx *ctx); /* 0 on success */
} link_backend;

const link_backend *link_find(const char *name);
const link_backend *link_at(size_t i); /* NULL past the end */
/* First usable backend in order of preference; NULL if none. */
const link_backend *link_auto(const link_ctx *ctx);

/* Runs a program and waits for it; returns its exit status, or -1. */
int proc_run(char *const argv[], int quiet);

#endif
