#ifndef MB_UTILS_H
#define MB_UTILS_H

#include "kernel/kernel.h"

void direct_cls(void);
void direct_print(const char*);
void direct_print_char(char);
int direct_read_char(unsigned char*);

/* The screen of a computer with UEFI (arch/x86_64/direct_fb.c). */
int direct_fb_init(char **, int *, int *);
void direct_fb_update(void);

#endif
