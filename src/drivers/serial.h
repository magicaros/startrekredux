#ifndef STAR_TREK_DRIVERS_SERIAL_H
#define STAR_TREK_DRIVERS_SERIAL_H

#include <stdint.h>

#define COM1_PORT 0x3F8

void serial_init(void);
void serial_putc(char c);
void serial_puts(const char *s);

/* Always outputs to COM1 (boot banner & fatal panics), guarded by TX timeout */
void kprintf_always(const char *fmt, ...);

#ifdef RELEASE_BUILD
/* Compile-time silent no-op in RELEASE=1 builds (preserves type checking & -Wall cleanliness) */
static inline void kprintf_noop(const char *fmt, ...) { (void)fmt; }
#define kprintf(...) do { if (0) kprintf_noop(__VA_ARGS__); } while (0)
#else
void kprintf(const char *fmt, ...);
#endif

#endif /* STAR_TREK_DRIVERS_SERIAL_H */
