/*
 * Linker backends.
 *
 *   builtin  Raicho's own linker (`raicho exe`): static executable, no C library.
 *   cc       `raicho cc` object + rcc-built runtime library, linked by the system C compiler.
 *   native   reserved for a Raicho/rcc linker that links C libraries itself (not available yet).
 */
#include <dirent.h>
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
    char *argv[] = { (char *)ctx->raicho, "exe", (char *)ctx->ir_path, "-o", (char *)ctx->out, NULL, NULL, NULL };
    if (ctx->windows) { argv[5] = "-F"; argv[6] = "pe"; }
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

/* ---- native: rcc alone (its own C library, assembler and linker) ---- */

static int has_rchb(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int found = 0;
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        size_t l = strlen(e->d_name);
        if (l > 5 && strcmp(e->d_name + l - 5, ".rchb") == 0) found = 1;
    }
    closedir(d);
    return found;
}

/* rcc's libc.a sits next to the rcc binary */
static int libc_next_to(const char *rcc) {
    char *slash = strrchr(rcc, '/');
    if (!slash) return 0;
    buf_t b = {0};
    buf_printf(&b, "%.*s/libc.a", (int)(slash - rcc), rcc);
    int ok = access(b.p, R_OK) == 0;
    free(b.p);
    return ok;
}

static const char *native_check(const link_ctx *ctx) {
    if (!ctx->rcc || access(ctx->rcc, X_OK) != 0) return "rcc not found (build it with make, or set CARM_RCC)";
    if (ctx->windows) {
        if (!ctx->rt_ir_win || !has_rchb(ctx->rt_ir_win)) return "the runtime for Windows (rt-windows/*.rchb) was not found";
        return NULL;
    }
#if !(defined(__linux__) && defined(__x86_64__))
    return "the native linker needs an x86-64 Linux host (or --target windows)";
#else
    if (!libc_next_to(ctx->rcc)) return "rcc's libc.a was not found next to rcc";
    if (!ctx->rt_ir || !has_rchb(ctx->rt_ir)) return "the runtime as IR (rt/*.rchb) was not found (run make, or set CARM_RT_IR)";
    return NULL;
#endif
}

static int native_run(const link_ctx *ctx) {
    const char *dir = ctx->windows ? ctx->rt_ir_win : ctx->rt_ir;
    char *argv[64];
    int n = 0;
    argv[n++] = (char *)ctx->rcc;
    if (ctx->windows) { argv[n++] = "-target"; argv[n++] = "x86_64-windows"; }
    else argv[n++] = "-frcc-libc";
    argv[n++] = (char *)ctx->ir_path;
    char *owned[40];
    int nowned = 0;
    DIR *d = opendir(dir);
    if (!d) { fprintf(stderr, "carm: cannot read %s\n", dir); return 1; }
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        size_t l = strlen(e->d_name);
        if (l > 5 && strcmp(e->d_name + l - 5, ".rchb") == 0 && n < 60 && nowned < 40) {
            buf_t b = {0};
            buf_printf(&b, "%s/%s", dir, e->d_name);
            owned[nowned++] = b.p;
            argv[n++] = b.p;
        }
    }
    closedir(d);
    argv[n++] = "-o";
    argv[n++] = (char *)ctx->out;
    argv[n] = NULL;
    int rc = proc_run(argv, 0);
    for (int i = 0; i < nowned; i++) free(owned[i]);
    if (rc != 0) fprintf(stderr, "carm: link failed (rcc exit status %d)\n", rc);
    return rc == 0 ? 0 : 1;
}

static const link_backend BACKENDS[] = {
    { "builtin", "Raicho's built-in linker; static executable without a C library", builtin_check, builtin_run },
    { "cc", "Raicho object + runtime library, linked by the system C compiler", cc_check, cc_run },
    { "native", "rcc alone: runtime as IR + rcc's own libc, no system C compiler (Linux x86-64; --target windows)", native_check, native_run },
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
    static const char *with_rt_win[] = { "native", NULL };
    const char *const *order = ctx->needs_runtime ? (ctx->windows ? with_rt_win : with_rt) : plain;
    for (int i = 0; order[i]; i++) {
        const link_backend *b = link_find(order[i]);
        if (b && !b->check(ctx)) return b;
    }
    return NULL;
}
