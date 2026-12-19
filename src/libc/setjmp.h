#ifndef STAR_TREK_LIBC_SETJMP_H
#define STAR_TREK_LIBC_SETJMP_H

#include <stdint.h>

typedef uint32_t jmp_buf[6];

int setjmp(jmp_buf env);
void longjmp(jmp_buf env, int val) __attribute__((noreturn));

#endif /* STAR_TREK_LIBC_SETJMP_H */
