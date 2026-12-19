/* Platform layer for POSIX systems (Linux, macOS): thin wrappers over the C library. */
#include <unistd.h>

#include "carm_rt.h"

long rt_write(long fd, const void *buf, long len) {
    const char *p = buf;
    long done = 0;
    while (done < len) {
        ssize_t n = write((int)fd, p + done, (size_t)(len - done));
        if (n < 0) return -1;
        done += n;
    }
    return done;
}

long rt_exit(long code) {
    _exit((int)code);
    return 0;
}
