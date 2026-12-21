#include "drivers/serial.h"
#include "drivers/io.h"
#include "libc/string.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef RELEASE_BUILD
#define SERIAL_TX_TIMEOUT      4096U
#define SERIAL_MAX_CONSEC_FAIL 4U
#else
#define SERIAL_TX_TIMEOUT      100000U
#define SERIAL_MAX_CONSEC_FAIL 16U
#endif

static bool     g_serial_present      = false;
static uint32_t g_serial_consec_fails = 0;

void serial_init(void) {
    g_serial_consec_fails = 0;

    /* Probe 16550A/8250 presence via Scratch Register (+7) & LSR (+5) */
    uint8_t lsr = inb(COM1_PORT + 5);
    if (lsr == 0xFFU) {
        g_serial_present = false;
        return;
    }

    outb(COM1_PORT + 7, 0xA5U);
    if (inb(COM1_PORT + 7) != 0xA5U) {
        /* Fallback: some QEMU/legacy UARTs might not emulate scratch reg; check IER */
        outb(COM1_PORT + 1, 0x00U);
        if (inb(COM1_PORT + 1) != 0x00U) {
            g_serial_present = false;
            return;
        }
    }

    outb(COM1_PORT + 1, 0x00); /* Disable all interrupts */
    outb(COM1_PORT + 3, 0x80); /* Enable DLAB (set baud rate divisor) */
    outb(COM1_PORT + 0, 0x01); /* Divisor low byte: 115200 baud */
    outb(COM1_PORT + 1, 0x00); /* Divisor high byte */
    outb(COM1_PORT + 3, 0x03); /* 8 bits, no parity, one stop bit (8N1) */
    outb(COM1_PORT + 2, 0xC7); /* Enable FIFO, clear them, 14-byte threshold */
    outb(COM1_PORT + 4, 0x0B); /* IRQs enabled, RTS/DSR set */

    g_serial_present = true;
}

static bool serial_wait_tx_ready(void) {
    for (uint32_t i = 0; i < SERIAL_TX_TIMEOUT; i++) {
        uint8_t lsr = inb(COM1_PORT + 5);
        if (lsr == 0xFFU) {
            g_serial_present = false;
            return false;
        }
        if ((lsr & 0x20U) != 0U) {
            g_serial_consec_fails = 0;
            return true;
        }
    }
    g_serial_consec_fails++;
    if (g_serial_consec_fails >= SERIAL_MAX_CONSEC_FAIL) {
        /* Avoid stalling if a POS serial peripheral or dead UART blocks TX */
        g_serial_present = false;
    }
    return false;
}

void serial_putc(char c) {
    if (!g_serial_present) {
        return;
    }
    if (c == '\n') {
        if (!serial_wait_tx_ready()) {
            return;
        }
        outb(COM1_PORT, '\r');
    }
    if (!serial_wait_tx_ready()) {
        return;
    }
    outb(COM1_PORT, (uint8_t)c);
}

void serial_puts(const char *s) {
    while (*s) {
        serial_putc(*s++);
    }
}

static void print_padded(const char *buf, int len, int width, char pad, bool left_align) {
    if (!left_align) {
        for (int i = len; i < width; i++) {
            serial_putc(pad);
        }
    }
    for (int i = 0; i < len; i++) {
        serial_putc(buf[i]);
    }
    if (left_align) {
        for (int i = len; i < width; i++) {
            serial_putc(' ');
        }
    }
}

static void print_u32_dec(uint32_t val, int width, char pad, bool left_align) {
    char buf[16];
    int pos = 0;
    if (val == 0) {
        buf[pos++] = '0';
    } else {
        while (val > 0) {
            buf[pos++] = (char)('0' + (val % 10U));
            val /= 10U;
        }
    }
    for (int i = 0; i < pos / 2; i++) {
        char tmp = buf[i];
        buf[i] = buf[pos - 1 - i];
        buf[pos - 1 - i] = tmp;
    }
    print_padded(buf, pos, width, pad, left_align);
}

static void print_i32_dec(int32_t val, int width, char pad, bool left_align) {
    if (val < 0) {
        serial_putc('-');
        if (width > 0) {
            width--;
        }
        uint32_t uval = (uint32_t)(-(val + 1)) + 1U;
        print_u32_dec(uval, width, pad, left_align);
    } else {
        print_u32_dec((uint32_t)val, width, pad, left_align);
    }
}

static void print_u64_hex(uint64_t val, int width, char pad, bool upper, bool left_align) {
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char buf[16];
    int pos = 0;

    if (val == 0) {
        buf[pos++] = '0';
    } else {
        while (val > 0) {
            buf[pos++] = digits[val & 0xFU];
            val >>= 4;
        }
    }
    for (int i = 0; i < pos / 2; i++) {
        char tmp = buf[i];
        buf[i] = buf[pos - 1 - i];
        buf[pos - 1 - i] = tmp;
    }
    print_padded(buf, pos, width, pad, left_align);
}

static void kvprintf(const char *fmt, va_list args) {
    if (!g_serial_present) {
        return;
    }

    while (*fmt) {
        if (*fmt != '%') {
            serial_putc(*fmt++);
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
                serial_putc(c);
                break;
            }
            case 's': {
                const char *s = va_arg(args, const char *);
                if (!s) {
                    s = "(null)";
                }
                print_padded(s, (int)strlen(s), width, ' ', left_align);
                break;
            }
            case 'd': {
                int32_t v = va_arg(args, int32_t);
                print_i32_dec(v, width, pad, left_align);
                break;
            }
            case 'u': {
                uint32_t v = va_arg(args, uint32_t);
                print_u32_dec(v, width, pad, left_align);
                break;
            }
            case 'x':
            case 'X': {
                bool upper = (*fmt == 'X');
                uint64_t v = is_long_long ? va_arg(args, uint64_t)
                                          : (uint64_t)va_arg(args, uint32_t);
                print_u64_hex(v, width, pad, upper, left_align);
                break;
            }
            case 'p': {
                uintptr_t p = (uintptr_t)va_arg(args, void *);
                serial_puts("0x");
                print_u64_hex((uint64_t)p, 8, '0', false, false);
                break;
            }
            case '%': {
                serial_putc('%');
                break;
            }
            case '\0':
                return;
            default:
                serial_putc('%');
                serial_putc(*fmt);
                break;
        }
        fmt++;
    }
}

void kprintf_always(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    kvprintf(fmt, args);
    va_end(args);
}

#ifndef RELEASE_BUILD
void kprintf(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    kvprintf(fmt, args);
    va_end(args);
}
#endif
