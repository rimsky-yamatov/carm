/*
 * carm - Ruby AOT compiler.
 *
 * Pipeline: Ruby source -> Prism AST -> Raicho IR (.rcht) -> `raicho exe` -> executable.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "buf.h"
#include "gen.h"
#include "link.h"

/* ---------- driver ---------- */

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "carm: cannot open %s: %s\n", path, strerror(errno)); return NULL; }
    buf_t b = {0};
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) { buf_reserve(&b, n); memcpy(b.p + b.n, tmp, n); b.n += n; }
    fclose(f);
    buf_reserve(&b, 0);
    b.p[b.n] = 0;
    *len = b.n;
    return (uint8_t *)b.p;
}

/* Tool lookup: $ENV, then next to the carm binary, then (for programs) $PATH. */
static char *find_tool(const char *envvar, const char *name, int fallback_path) {
    const char *env = getenv(envvar);
    if (env && *env) return strdup(env);
    char self[4096];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        self[n] = 0;
        char *slash = strrchr(self, '/');
        if (slash) {
            *slash = 0;
            buf_t b = {0};
            buf_printf(&b, "%s/%s", self, name);
            if (access(b.p, R_OK) == 0) return b.p;
            free(b.p);
        }
    }
    return fallback_path ? strdup(name) : NULL;
}

static void usage(FILE *f) {
    fprintf(f,
        "carm %s - Ruby AOT compiler (Raicho backend)\n"
        "usage:\n"
        "  carm build [-o OUT] [--linker NAME] [--target windows] FILE.rb   compile to a single executable\n"
        "  carm run [--linker NAME] FILE.rb              build to a temporary file and run it\n"
        "  carm ir FILE.rb                               print the generated Raicho IR\n"
        "  carm linkers                                  list linker backends\n"
        "  carm --version\n"
        "environment: CARM_LINKER, CARM_RAICHO, CARM_RCC, CARM_RUNTIME, CARM_RT_IR, CC\n", CARM_VERSION);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--version") == 0) { printf("carm %s\n", CARM_VERSION); return 0; }
    if (argc < 2) { usage(stderr); return 2; }
    const char *cmd = argv[1];

    char *raicho = find_tool("CARM_RAICHO", "raicho", 1);
    char *rt_lib = find_tool("CARM_RUNTIME", "libcarmrt.a", 0);
    const char *linker = getenv("CARM_LINKER");
    if (linker && !*linker) linker = NULL;
    char *rcc = find_tool("CARM_RCC", "rcc", 0);
    char *rt_ir = find_tool("CARM_RT_IR", "rt", 0);
    char *rt_ir_win = find_tool("CARM_RT_IR_WIN", "rt-windows", 0);
    link_ctx ctx = { 0 };
    ctx.raicho = raicho;
    ctx.rt_lib = rt_lib;
    ctx.rcc = rcc;
    ctx.rt_ir = rt_ir;
    ctx.rt_ir_win = rt_ir_win;

    if (strcmp(cmd, "linkers") == 0) {
        const link_backend *def = link_auto(&ctx);
        for (size_t i = 0; link_at(i); i++) {
            const link_backend *b = link_at(i);
            const char *why = b->check(&ctx);
            printf("%-8s %s%s%s\n", b->name, why ? "unavailable" : "available", why ? ": " : "", why ? why : "");
            printf("         %s%s\n", b->help, (def == b) ? "  [default]" : "");
        }
        return 0;
    }

    const char *out = NULL, *input = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) out = argv[++i];
        else if (strcmp(argv[i], "--linker") == 0 && i + 1 < argc) linker = argv[++i];
        else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            const char *t = argv[++i];
            if (strcmp(t, "windows") == 0) ctx.windows = 1;
            else if (strcmp(t, "linux") != 0) { fprintf(stderr, "carm: unknown target '%s' (linux or windows)\n", t); return 2; }
        }
        else if (strcmp(argv[i], "-v") == 0) ctx.verbose = 1;
        else if (!input) input = argv[i];
        else { usage(stderr); return 2; }
    }
    if (!input || (strcmp(cmd, "build") && strcmp(cmd, "run") && strcmp(cmd, "ir"))) { usage(stderr); return 2; }

    size_t len;
    uint8_t *source = read_file(input, &len);
    if (!source) return 1;
    int needs_rt = 0;
    char *ir = carm_compile(input, source, len, &needs_rt);
    ctx.needs_runtime = needs_rt;
    free(source);
    if (!ir) return 1;
    if (strcmp(cmd, "ir") == 0) { fputs(ir, stdout); free(ir); return 0; }

    const link_backend *be;
    if (ctx.windows && strcmp(cmd, "run") == 0) { fprintf(stderr, "carm: a Windows executable cannot be run here; use `carm build --target windows`\n"); return 2; }
    if (linker) {
        be = link_find(linker);
        if (!be) { fprintf(stderr, "carm: unknown linker '%s' (see `carm linkers`)\n", linker); return 2; }
        const char *why = be->check(&ctx);
        if (why) { fprintf(stderr, "carm: linker '%s' is not available: %s\n", linker, why); return 1; }
        if (ctx.windows && strcmp(be->name, "cc") == 0) {
            fprintf(stderr, "carm: the cc linker cannot build Windows executables; use the native or builtin linker\n");
            return 1;
        }
        if (needs_rt && strcmp(be->name, "builtin") == 0) {
            fprintf(stderr, "carm: this program needs the runtime library; use --linker cc\n");
            return 1;
        }
    } else {
        be = link_auto(&ctx);
        if (!be) { fprintf(stderr, "carm: no usable linker (see `carm linkers`)\n"); return 1; }
    }

    char tmpl[4096], exe[4096], irpath[4200];
    const char *tmpdir = getenv("TMPDIR");
    snprintf(tmpl, sizeof tmpl, "%s/carm-XXXXXX", tmpdir && *tmpdir ? tmpdir : "/tmp");
    char *dir = mkdtemp(tmpl);
    if (!dir) { perror("carm: mkdtemp"); return 1; }
    snprintf(irpath, sizeof irpath, "%s/main.rcht", dir);
    FILE *f = fopen(irpath, "wb");
    if (!f) { perror("carm: write IR"); return 1; }
    fputs(ir, f);
    fclose(f);
    free(ir);

    if (strcmp(cmd, "run") == 0) snprintf(exe, sizeof exe, "%s/a.out", dir);
    else if (out) snprintf(exe, sizeof exe, "%s", out);
    else {
        snprintf(exe, sizeof exe, "%s", input);
        size_t l = strlen(exe);
        if (l > 3 && strcmp(exe + l - 3, ".rb") == 0) exe[l - 3] = 0; else strncat(exe, ".out", sizeof exe - l - 1);
        if (ctx.windows) strncat(exe, ".exe", sizeof exe - strlen(exe) - 1);
    }

    ctx.ir_path = irpath;
    ctx.out = exe;
    ctx.tmpdir = dir;
    if (ctx.verbose) fprintf(stderr, "carm: linker %s\n", be->name);
    int ret = be->run(&ctx);
    if (ret == 0 && strcmp(cmd, "run") == 0) {
        char *run_argv[] = { exe, NULL };
        ret = proc_run(run_argv, 0);
    }
    unlink(irpath);
    if (strcmp(cmd, "run") == 0) unlink(exe);
    rmdir(dir);
    free(raicho);
    free(rt_lib);
    free(rcc);
    free(rt_ir);
    free(rt_ir_win);
    return ret;
}
