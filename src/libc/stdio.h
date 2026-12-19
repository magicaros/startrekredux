#ifndef STAR_TREK_LIBC_STDIO_H
#define STAR_TREK_LIBC_STDIO_H

#include <stdarg.h>
#include <stddef.h>

int vsprintf(char *buf, const char *fmt, va_list args);
int sprintf(char *buf, const char *fmt, ...);

#endif /* STAR_TREK_LIBC_STDIO_H */
