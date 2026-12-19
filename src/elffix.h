#ifndef CARM_ELFFIX_H
#define CARM_ELFFIX_H
/* Rewrites undefined STT_FUNC symbols of an ELF64 object to STT_NOTYPE (see elffix.c). 0 on success. */
int elf_fix_und(const char *path);
#endif
