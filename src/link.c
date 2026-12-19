/*
 * Linker backends.
 *
 *   builtin  Raicho's own linker (`raicho exe`): static executable, no C library.
 *   cc       `raicho cc` object + rcc-built runtime library, linked by the system C compiler.
 *   native   reserved for a Raicho/rcc linker that links C libraries itself (not available yet).
 */
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "buf.h"
#include "elffix.h"
#include "link.h"

extern char **environ;

int proc_run(char *const argv[], int quiet) {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (quiet) {
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    }
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        if (!quiet) fprintf(stderr, "carm: cannot run %s: %s\n", argv[0], strerror(rc));
        return -1;
    }
    int status;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int on_path(const char *prog) {
    if (strchr(prog, '/')) return access(prog, X_OK) == 0;
    const char *path = getenv("PATH");
    if (!path) return 0;
    char *copy = strdup(path), *save = NULL;
    int found = 0;
    for (char *d = strtok_r(copy, ":", &save); d && !found; d = strtok_r(NULL, ":", &save)) {
        buf_t b = {0};
        buf_printf(&b, "%s/%s", *d ? d : ".", prog);
        found = access(b.p, X_OK) == 0;
        free(b.p);
    }
    free(copy);
    return found;
}

static const char *find_cc(void) {
    const char *env = getenv("CC");
    if (env && *env && on_path(env)) return env;
    static const char *cands[] = { "cc", "gcc", "clang", NULL };
    for (int i = 0; cands[i]; i++) if (on_path(cands[i])) return cands[i];
    return NULL;
}

/* ---- builtin ---- */

static const char *builtin_check(const link_ctx *ctx) {
    (void)ctx;
    return NULL;
}

static int builtin_run(const link_ctx *ctx) {
    char *argv[] = { (char *)ctx->raicho, "exe", (char *)ctx->ir_path, "-o", (char *)ctx->out, NULL };
    int rc = proc_run(argv, 0);
    if (rc != 0) fprintf(stderr, "carm: backend failed (raicho exit status %d)\n", rc);
    return rc == 0 ? 0 : 1;
}

/* ---- cc ---- */

static const char *cc_check(const link_ctx *ctx) {
    if (!ctx->rt_lib || access(ctx->rt_lib, R_OK) != 0) return "runtime library libcarmrt.a not found (run make, or set CARM_RUNTIME)";
    if (!find_cc()) return "no C compiler found (set CC, or install cc/gcc/clang)";
    return NULL;
}

static int cc_run(const link_ctx *ctx) {
    buf_t obj = {0};
    buf_printf(&obj, "%s/main.o", ctx->tmpdir);
    char *a1[] = { (char *)ctx->raicho, "cc", (char *)ctx->ir_path, "-o", obj.p, NULL };
    int rc = proc_run(a1, 0);
    if (rc != 0) {
        fprintf(stderr, "carm: backend failed (raicho cc exit status %d)\n", rc);
        free(obj.p);
        return 1;
    }
    elf_fix_und(obj.p); /* see elffix.c */
    const char *cc = find_cc();
    /* prefer a fully static executable; fall back to dynamic linking when no static libc is installed */
    char *a2[] = { (char *)cc, "-static", obj.p, (char *)ctx->rt_lib, "-o", (char *)ctx->out, NULL };
    rc = proc_run(a2, 1);
    if (rc != 0) {
        if (ctx->verbose) fprintf(stderr, "carm: static link failed, linking dynamically\n");
        char *a3[] = { (char *)cc, obj.p, (char *)ctx->rt_lib, "-o", (char *)ctx->out, NULL };
        rc = proc_run(a3, 0);
    }
    unlink(obj.p);
    free(obj.p);
    if (rc != 0) fprintf(stderr, "carm: link failed (%s exit status %d)\n", cc, rc);
    return rc == 0 ? 0 : 1;
}

/* ---- native (placeholder) ---- */

static const char *native_check(const link_ctx *ctx) {
    (void)ctx;
    return "Raicho/rcc cannot link C libraries themselves yet";
}

static int native_run(const link_ctx *ctx) {
    (void)ctx;
    return 1;
}

static const link_backend BACKENDS[] = {
    { "builtin", "Raicho's built-in linker; static executable without a C library", builtin_check, builtin_run },
    { "cc", "Raicho object + runtime library, linked by the system C compiler", cc_check, cc_run },
    { "native", "Raicho/rcc linking C libraries by themselves (reserved)", native_check, native_run },
};
#define NBACKENDS (sizeof BACKENDS / sizeof BACKENDS[0])

const link_backend *link_find(const char *name) {
    for (size_t i = 0; i < NBACKENDS; i++)
        if (strcmp(BACKENDS[i].name, name) == 0) return &BACKENDS[i];
    return NULL;
}

const link_backend *link_at(size_t i) { return i < NBACKENDS ? &BACKENDS[i] : NULL; }

const link_backend *link_auto(const link_ctx *ctx) {
    /* Programs that need no runtime use the built-in linker. Others prefer a Raicho/rcc-only
     * path when one exists, then the system C compiler. */
    static const char *plain[] = { "builtin", NULL };
    static const char *with_rt[] = { "native", "cc", NULL };
    const char *const *order = ctx->needs_runtime ? with_rt : plain;
    for (int i = 0; order[i]; i++) {
        const link_backend *b = link_find(order[i]);
        if (b && !b->check(ctx)) return b;
    }
    return NULL;
}
