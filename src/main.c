/*
 * carm - Ruby AOT compiler.
 *
 * Pipeline: Ruby source -> Prism AST -> Raicho IR (.rcht) -> `raicho exe` -> executable.
 *
 * Milestone 0 (walking skeleton): programs made of top-level `puts` / `print`
 * calls with string or non-negative integer literal arguments. Everything else
 * is rejected with a located diagnostic instead of being miscompiled.
 */
#include <errno.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "prism.h"

#define CARM_VERSION "0.0.1"

extern char **environ;

/* ---------- growable text buffer ---------- */

typedef struct {
    char *p;
    size_t n, cap;
} buf_t;

static void buf_reserve(buf_t *b, size_t extra) {
    if (b->n + extra + 1 <= b->cap) return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->n + extra + 1) cap *= 2;
    b->p = realloc(b->p, cap);
    if (!b->p) { fprintf(stderr, "carm: out of memory\n"); exit(1); }
    b->cap = cap;
}

static void buf_printf(buf_t *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int len = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    buf_reserve(b, (size_t)len);
    vsnprintf(b->p + b->n, (size_t)len + 1, fmt, ap2);
    va_end(ap2);
    b->n += (size_t)len;
}

/* ---------- code generation ---------- */

/* print_u64 / print_nl built on rt_write; see vendor/raicho/samples/print.rcht. */
static const char PRELUDE[] =
    "func @rt_write(i64, ptr, i64) -> i64 cc=c link=extern_decl\n"
    "global @nl: [1 x i8] const align=1 = bytes(\"0a\")\n"
    "\n"
    "func @print_nl() -> i64 cc=c {\n"
    "entry():\n"
    "  %p = globaladdr @nl\n"
    "  %r = call @rt_write(1, %p, 1)\n"
    "  ret %r\n"
    "}\n"
    "\n"
    "func @print_u64(i64) -> i64 cc=c {\n"
    "  slot 0: size=32 align=8\n"
    "entry(%v: i64):\n"
    "  %b = slotaddr 0\n"
    "  br dig(%v, 32, %b)\n"
    "dig(%x: i64, %pos: i64, %base: ptr):\n"
    "  %pos2 = sub.i64 %pos, 1\n"
    "  %d = urem.i64 %x, 10\n"
    "  %c = add.i64 %d, 48\n"
    "  %c8 = trunc.i8 %c\n"
    "  %p = ptradd %base, %pos2\n"
    "  store.i8 %p, %c8\n"
    "  %x2 = udiv.i64 %x, 10\n"
    "  %z = ne.i64 %x2, 0\n"
    "  brif %z, dig(%x2, %pos2, %base), out(%pos2, %base)\n"
    "out(%q: i64, %bb: ptr):\n"
    "  %pp = ptradd %bb, %q\n"
    "  %len = sub.i64 32, %q\n"
    "  %r = call @rt_write(1, %pp, %len)\n"
    "  ret %r\n"
    "}\n\n";

typedef struct {
    const pm_parser_t *parser;
    const uint8_t *src;
    const char *path;
    buf_t data; /* global string definitions */
    buf_t body; /* body of @main */
    int nstr, ntmp;
} gen_t;

static uint32_t line_of(const gen_t *g, const pm_node_t *n) {
    pm_line_column_t lc = pm_line_offset_list_line_column(pm_parser_line_offsets(g->parser), n->location.start, 1);
    return (uint32_t)lc.line;
}

static int unsupported(const gen_t *g, const pm_node_t *n, const char *what) {
    fprintf(stderr, "%s:%u: carm: unsupported %s (%s)\n", g->path, line_of(g, n), what, pm_node_type(n->type));
    return 0;
}

static void emit_bytes(gen_t *g, const uint8_t *s, size_t len, int add_nl) {
    size_t total = len + (add_nl ? 1 : 0);
    if (total == 0) return;
    int id = g->nstr++;
    buf_printf(&g->data, "global @s%d: [%zu x i8] const align=1 = bytes(\"", id, total);
    for (size_t i = 0; i < len; i++) buf_printf(&g->data, "%02x", s[i]);
    if (add_nl) buf_printf(&g->data, "0a");
    buf_printf(&g->data, "\")\n");
    int t = g->ntmp++;
    buf_printf(&g->body, "  %%p%d = globaladdr @s%d\n  %%t%d = call @rt_write(1, %%p%d, %zu)\n", t, id, t, t, total);
}

static int emit_newline(gen_t *g) {
    buf_printf(&g->body, "  %%t%d = call @print_nl()\n", g->ntmp++);
    return 1;
}

static int emit_arg(gen_t *g, const pm_node_t *arg, int newline) {
    if (arg->type == PM_STRING_NODE) {
        const pm_string_node_t *s = (const pm_string_node_t *)arg;
        const uint8_t *bytes = pm_string_source(&s->unescaped);
        size_t len = pm_string_length(&s->unescaped);
        int has_nl = newline && !(len > 0 && bytes[len - 1] == '\n');
        emit_bytes(g, bytes, len, has_nl);
        if (newline && len == 0) emit_newline(g);
        return 1;
    }
    if (arg->type == PM_INTEGER_NODE) {
        const pm_integer_t *v = &((const pm_integer_node_t *)arg)->value;
        if (v->negative) return unsupported(g, arg, "negative integer literal");
        if (v->length > 2) return unsupported(g, arg, "integer literal larger than 64 bits");
        uint64_t val = (uint64_t)v->words.value[0] | ((uint64_t)v->words.value[1] << 32);
        if (val > (uint64_t)INT64_MAX) return unsupported(g, arg, "integer literal larger than 2^63-1");
        buf_printf(&g->body, "  %%t%d = call @print_u64(%llu)\n", g->ntmp++, (unsigned long long)val);
        if (newline) emit_newline(g);
        return 1;
    }
    return unsupported(g, arg, "argument expression");
}

static int emit_stmt(gen_t *g, const pm_node_t *n) {
    if (n->type != PM_CALL_NODE) return unsupported(g, n, "statement");
    const pm_call_node_t *c = (const pm_call_node_t *)n;
    if (c->receiver || c->block) return unsupported(g, n, "method call with receiver or block");
    const uint8_t *name = g->src + c->message_loc.start;
    size_t nlen = c->message_loc.length;
    int newline;
    if (nlen == 4 && memcmp(name, "puts", 4) == 0) newline = 1;
    else if (nlen == 5 && memcmp(name, "print", 5) == 0) newline = 0;
    else return unsupported(g, n, "method call (only puts/print exist in milestone 0)");

    const pm_arguments_node_t *args = c->arguments;
    if (!args || args->arguments.size == 0) {
        if (newline) emit_newline(g);
        return 1;
    }
    for (uint32_t i = 0; i < args->arguments.size; i++)
        if (!emit_arg(g, args->arguments.nodes[i], newline)) return 0;
    return 1;
}

/* Returns the IR text, or NULL after printing diagnostics. */
static char *compile_source(const char *path, const uint8_t *source, size_t len) {
    pm_arena_t *arena = pm_arena_new();
    pm_parser_t *parser = pm_parser_new(arena, source, len, NULL);
    pm_node_t *root = pm_parse(parser);
    char *result = NULL;

    gen_t g = {0};
    g.parser = parser;
    g.src = source;
    g.path = path;

    int nerr = 0;
    for (const pm_diagnostic_t *d = pm_parser_errors_first(parser); d; d = pm_diagnostic_next(d)) {
        pm_line_column_t lc = pm_line_offset_list_line_column(pm_parser_line_offsets(parser), pm_diagnostic_location(d).start, 1);
        fprintf(stderr, "%s:%u: syntax error: %s\n", path, (unsigned)lc.line, pm_diagnostic_message(d));
        nerr++;
    }
    if (nerr == 0 && root->type == PM_PROGRAM_NODE) {
        const pm_statements_node_t *st = ((const pm_program_node_t *)root)->statements;
        int ok = 1;
        if (st)
            for (uint32_t i = 0; ok && i < st->body.size; i++) ok = emit_stmt(&g, st->body.nodes[i]);
        if (ok) {
            buf_t out = {0};
            buf_printf(&out, "; generated by carm %s from %s\n", CARM_VERSION, path);
            buf_printf(&out, "%s", PRELUDE);
            if (g.data.p) buf_printf(&out, "%s\n", g.data.p);
            buf_printf(&out, "func @main() -> i32 cc=c {\nentry():\n");
            if (g.body.p) buf_printf(&out, "%s", g.body.p);
            buf_printf(&out, "  ret 0\n}\n");
            result = out.p;
        }
    }
    free(g.data.p);
    free(g.body.p);
    pm_parser_free(parser);
    pm_arena_free(arena);
    return result;
}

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
    char *ir = compile_source(input, source, len);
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
