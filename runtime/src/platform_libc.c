/* Platform layer on top of a C library: Linux and macOS (POSIX) and Windows (msvcrt). */
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#define SYS_WRITE(fd, p, n) _write((int)(fd), (p), (unsigned)(n))
#else
#include <unistd.h>
#define SYS_WRITE(fd, p, n) write((int)(fd), (p), (size_t)(n))
#endif

#include "carm_rt.h"

/* stdout is buffered; every output of a carm program goes through rt_write, so ordering is kept. */
static char outbuf[8192];
static size_t outn;
static int registered;

static int64_t raw_write(int64_t fd, const char *p, int64_t len) {
    int64_t done = 0;
    while (done < len) {
        int64_t n = SYS_WRITE(fd, p + done, len - done);
        if (n < 0) return -1;
        done += n;
    }
    return done;
}

static void flush_out(void) {
    if (outn) { raw_write(1, outbuf, (int64_t)outn); outn = 0; }
}

int64_t rt_write(int64_t fd, const void *buf, int64_t len) {
    if (!registered) { registered = 1; atexit(flush_out); }
    if (fd == 1) {
        if ((size_t)len >= sizeof outbuf) { flush_out(); return raw_write(1, buf, len); }
        if (outn + (size_t)len > sizeof outbuf) flush_out();
        memcpy(outbuf + outn, buf, (size_t)len);
        outn += (size_t)len;
        return len;
    }
    flush_out();
    return raw_write(fd, buf, len);
}

int64_t rt_exit(int64_t code) {
    flush_out();
    _exit((int)code);
    return 0;
}
