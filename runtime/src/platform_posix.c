/* Platform layer for POSIX systems (Linux, macOS): thin wrappers over the C library. */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "carm_rt.h"

/* stdout is buffered; every output of a carm program goes through rt_write, so ordering is kept. */
static char outbuf[8192];
static size_t outn;
static int registered;

static long raw_write(long fd, const char *p, long len) {
    long done = 0;
    while (done < len) {
        ssize_t n = write((int)fd, p + done, (size_t)(len - done));
        if (n < 0) return -1;
        done += n;
    }
    return done;
}

static void flush_out(void) {
    if (outn) { raw_write(1, outbuf, (long)outn); outn = 0; }
}

long rt_write(long fd, const void *buf, long len) {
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

long rt_exit(long code) {
    flush_out();
    _exit((int)code);
    return 0;
}
