/*
 * carm - Ruby AOT compiler.
 *
 * Pipeline: Ruby source -> Prism AST -> Raicho IR (.rcht) -> `raicho exe` -> executable.
 */
#include <errno.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "buf.h"
#include "gen.h"

extern char **environ;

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

static int run_cmd(char *const argv[]) {
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ);
    if (rc != 0) { fprintf(stderr, "carm: cannot run %s: %s\n", argv[0], strerror(rc)); return -1; }
    int status;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* raicho is looked up via $CARM_RAICHO, next to the carm binary, then $PATH. */
static char *find_raicho(void) {
    const char *env = getenv("CARM_RAICHO");
    if (env && *env) return strdup(env);
    char self[4096];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        self[n] = 0;
        char *slash = strrchr(self, '/');
        if (slash) {
            *slash = 0;
            buf_t b = {0};
            buf_printf(&b, "%s/raicho", self);
            if (access(b.p, X_OK) == 0) return b.p;
            free(b.p);
        }
    }
    return strdup("raicho");
}

static void usage(FILE *f) {
    fprintf(f,
        "carm %s - Ruby AOT compiler (Raicho backend)\n"
        "usage:\n"
        "  carm build [-o OUT] FILE.rb    compile to a single executable (default OUT: FILE without .rb)\n"
        "  carm run FILE.rb               build to a temporary file and run it\n"
        "  carm ir FILE.rb                print the generated Raicho IR\n"
        "  carm --version\n", CARM_VERSION);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--version") == 0) { printf("carm %s\n", CARM_VERSION); return 0; }
    if (argc < 3) { usage(stderr); return 2; }
    const char *cmd = argv[1];
    const char *out = NULL, *input = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) out = argv[++i];
        else if (!input) input = argv[i];
        else { usage(stderr); return 2; }
    }
    if (!input || (strcmp(cmd, "build") && strcmp(cmd, "run") && strcmp(cmd, "ir"))) { usage(stderr); return 2; }

    size_t len;
    uint8_t *source = read_file(input, &len);
    if (!source) return 1;
    char *ir = carm_compile(input, source, len);
    free(source);
    if (!ir) return 1;
    if (strcmp(cmd, "ir") == 0) { fputs(ir, stdout); free(ir); return 0; }

    char tmpl[4096], exe[4096];
    const char *tmpdir = getenv("TMPDIR");
    snprintf(tmpl, sizeof tmpl, "%s/carm-XXXXXX", tmpdir && *tmpdir ? tmpdir : "/tmp");
    char *dir = mkdtemp(tmpl);
    if (!dir) { perror("carm: mkdtemp"); return 1; }
    char irpath[4200];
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
    }

    char *raicho = find_raicho();
    char *build_argv[] = { raicho, "exe", irpath, "-o", exe, NULL };
    int rc = run_cmd(build_argv);
    int ret = rc == 0 ? 0 : 1;
    if (rc != 0) fprintf(stderr, "carm: backend failed (raicho exit status %d)\n", rc);
    if (ret == 0 && strcmp(cmd, "run") == 0) {
        char *run_argv[] = { exe, NULL };
        ret = run_cmd(run_argv);
    }
    unlink(irpath);
    if (strcmp(cmd, "run") == 0) unlink(exe);
    rmdir(dir);
    free(raicho);
    return ret;
}
