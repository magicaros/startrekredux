#include "libc/stdio.h"
#include "libc/string.h"

#include <stdbool.h>
#include <stdint.h>

static void buf_putc(char **out, char c) {
    *(*out)++ = c;
}

static void buf_padded(char **out, const char *s, int len, int width, char pad, bool left_align) {
    if (!left_align) {
        for (int i = len; i < width; i++) {
            buf_putc(out, pad);
        }
    }
    for (int i = 0; i < len; i++) {
        buf_putc(out, s[i]);
    }
    if (left_align) {
        for (int i = len; i < width; i++) {
            buf_putc(out, ' ');
        }
    }
}

static void buf_u32_dec(char **out, uint32_t val, int width, char pad, bool left_align) {
    char tmp[16];
    int pos = 0;
    if (val == 0) {
        tmp[pos++] = '0';
    } else {
        while (val > 0) {
            tmp[pos++] = (char)('0' + (val % 10U));
            val /= 10U;
        }
    }
    for (int i = 0; i < pos / 2; i++) {
        char c = tmp[i];
        tmp[i] = tmp[pos - 1 - i];
        tmp[pos - 1 - i] = c;
    }
    buf_padded(out, tmp, pos, width, pad, left_align);
}

static void buf_i32_dec(char **out, int32_t val, int width, char pad, bool left_align) {
    if (val < 0) {
        buf_putc(out, '-');
        if (width > 0) {
            width--;
        }
        uint32_t uval = (uint32_t)(-(val + 1)) + 1U;
        buf_u32_dec(out, uval, width, pad, left_align);
    } else {
        buf_u32_dec(out, (uint32_t)val, width, pad, left_align);
    }
}

static void buf_u64_hex(char **out, uint64_t val, int width, char pad, bool upper, bool left_align) {
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[16];
    int pos = 0;
    if (val == 0) {
        tmp[pos++] = '0';
    } else {
        while (val > 0) {
            tmp[pos++] = digits[val & 0xFU];
            val >>= 4;
        }
    }
    for (int i = 0; i < pos / 2; i++) {
        char c = tmp[i];
        tmp[i] = tmp[pos - 1 - i];
        tmp[pos - 1 - i] = c;
    }
    buf_padded(out, tmp, pos, width, pad, left_align);
}

int vsprintf(char *buf, const char *fmt, va_list args) {
    char *out = buf;

    while (*fmt) {
        if (*fmt != '%') {
            buf_putc(&out, *fmt++);
            continue;
        }
        fmt++;

        char pad = ' ';
        int width = 0;
        bool left_align = false;
        bool is_long_long = false;

        if (*fmt == '-') {
            left_align = true;
            fmt++;
        }
        if (*fmt == '0') {
            if (!left_align) {
                pad = '0';
            }
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        if (*fmt == '.') {
            fmt++;
            while (*fmt >= '0' && *fmt <= '9') {
                fmt++;
            }
        }
        if (*fmt == 'l') {
            fmt++;
            if (*fmt == 'l') {
                is_long_long = true;
                fmt++;
            }
        }

        switch (*fmt) {
            case 'c': {
                char c = (char)va_arg(args, int);
                buf_putc(&out, c);
                break;
            }
            case 's': {
                const char *s = va_arg(args, const char *);
                if (!s) {
                    s = "(null)";
                }
                buf_padded(&out, s, (int)strlen(s), width, ' ', left_align);
                break;
            }
            case 'd':
            case 'i': {
                int32_t v = va_arg(args, int32_t);
                buf_i32_dec(&out, v, width, pad, left_align);
                break;
            }
            case 'u': {
                uint32_t v = va_arg(args, uint32_t);
                buf_u32_dec(&out, v, width, pad, left_align);
                break;
            }
            case 'x':
            case 'X': {
                bool upper = (*fmt == 'X');
                uint64_t v = is_long_long ? va_arg(args, uint64_t)
                                          : (uint64_t)va_arg(args, uint32_t);
                buf_u64_hex(&out, v, width, pad, upper, left_align);
                break;
            }
            case 'p': {
                uintptr_t p = (uintptr_t)va_arg(args, void *);
                buf_putc(&out, '0');
                buf_putc(&out, 'x');
                buf_u64_hex(&out, (uint64_t)p, 8, '0', false, false);
                break;
            }
            case '%': {
                buf_putc(&out, '%');
                break;
            }
            case '\0':
                goto done;
            default:
                buf_putc(&out, '%');
                buf_putc(&out, *fmt);
                break;
        }
        fmt++;
    }

done:
    *out = '\0';
    return (int)(out - buf);
}

int sprintf(char *buf, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int n = vsprintf(buf, fmt, args);
    va_end(args);
    return n;
}
