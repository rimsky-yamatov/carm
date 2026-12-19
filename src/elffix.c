/*
 * Workaround for objects written by Raicho / rcc: undefined function symbols are emitted as
 * STT_FUNC. GNU ld then resolves a reference to a glibc IFUNC symbol (memcpy, memset, ...) in a
 * static link to the IFUNC *resolver* instead of going through the IPLT, and the program crashes.
 * Marking undefined symbols STT_NOTYPE, as gcc and clang do, fixes that.
 * This should eventually be fixed in Raicho's ELF writer; the function is then a no-op.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "elffix.h"

int elf_fix_und(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *d = malloc((size_t)n);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(d); return -1; }
    fclose(f);

    int changed = 0;
    if (n > 64 && memcmp(d, "\177ELF", 4) == 0 && d[4] == 2 && d[5] == 1) {
        uint64_t shoff;
        uint16_t shentsize, shnum;
        memcpy(&shoff, d + 0x28, 8);
        memcpy(&shentsize, d + 0x3A, 2);
        memcpy(&shnum, d + 0x3C, 2);
        for (uint16_t i = 0; i < shnum && shoff + (uint64_t)(i + 1) * shentsize <= (uint64_t)n; i++) {
            unsigned char *sh = d + shoff + (uint64_t)i * shentsize;
            uint32_t type;
            uint64_t off, size, entsize;
            memcpy(&type, sh + 4, 4);
            memcpy(&off, sh + 0x18, 8);
            memcpy(&size, sh + 0x20, 8);
            memcpy(&entsize, sh + 0x38, 8);
            if (type != 2 /* SHT_SYMTAB */ || entsize != 24 || off + size > (uint64_t)n) continue;
            for (uint64_t k = 1; k < size / 24; k++) {
                unsigned char *sym = d + off + k * 24;
                uint16_t shndx;
                memcpy(&shndx, sym + 6, 2);
                if (shndx == 0 && (sym[4] & 0xf) == 2 /* STT_FUNC */) { sym[4] &= 0xf0; changed = 1; }
            }
        }
    }
    int rc = 0;
    if (changed) {
        f = fopen(path, "wb");
        if (!f || fwrite(d, 1, (size_t)n, f) != (size_t)n) rc = -1;
        if (f) fclose(f);
    }
    free(d);
    return rc;
}
