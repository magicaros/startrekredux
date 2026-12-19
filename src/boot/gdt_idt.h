#ifndef STAR_TREK_BOOT_GDT_IDT_H
#define STAR_TREK_BOOT_GDT_IDT_H

#include <stdint.h>

typedef struct {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax;
    uint32_t int_no, err_code;
    uint32_t eip, cs, eflags;
} __attribute__((packed)) x86_regs_t;

typedef void (*irq_handler_t)(const x86_regs_t *regs);

void gdt_idt_init(void);
void pic_remap(void);
void pic_unmask_irq(uint8_t irq);
void pic_mask_irq(uint8_t irq);
void pic_send_eoi(uint8_t irq);

void irq_register_handler(uint8_t irq, irq_handler_t handler);

/* Program PIT channel 0 to the requested frequency in centi-Hz (e.g., 6015 = 60.15 Hz) */
void pit_init_centihz(uint32_t centihz);
uint32_t pit_get_ticks(void);

static inline void x86_sti(void) {
    __asm__ volatile ("sti");
}

static inline void x86_cli(void) {
    __asm__ volatile ("cli");
}

#endif /* STAR_TREK_BOOT_GDT_IDT_H */
