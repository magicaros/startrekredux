; Multiboot1 header constants
MB_MAGIC    equ 0x1BADB002
MB_ALIGN    equ 1 << 0          ; Align loaded modules on page boundaries
MB_MEMINFO  equ 1 << 1          ; Provide memory map
MB_VIDMODE  equ 1 << 2          ; Request VESA Linear Framebuffer
MB_FLAGS    equ MB_ALIGN | MB_MEMINFO | MB_VIDMODE
MB_CHECKSUM equ -(MB_MAGIC + MB_FLAGS)

; Desired VESA graphics mode (800x600x32 fits in 2 MB / 4 MB 1990s VESA 2.0 cards)
VESA_WIDTH  equ 800
VESA_HEIGHT equ 600
VESA_BPP    equ 32

section .multiboot
align 4
    dd MB_MAGIC
    dd MB_FLAGS
    dd MB_CHECKSUM
    ; AOUT kludge fields (unused for ELF, must be 0)
    dd 0                        ; header_addr
    dd 0                        ; load_addr
    dd 0                        ; load_end_addr
    dd 0                        ; bss_end_addr
    dd 0                        ; entry_addr
    ; Video mode fields (active when bit 2 of flags is set)
    dd 0                        ; mode_type: 0 = linear graphics mode
    dd VESA_WIDTH               ; width
    dd VESA_HEIGHT              ; height
    dd VESA_BPP                 ; depth (bits per pixel)

section .bss
align 16
stack_bottom:
    resb 16384                  ; 16 KB kernel stack
stack_top:

section .text
global _start
extern kmain

_start:
    cli                         ; Disable interrupts until IDT is configured

    ; Set up 16-byte aligned 16 KB stack
    mov esp, stack_top
    and esp, 0xFFFFFFF0

    ; Pass Multiboot1 arguments to kmain(uint32_t magic, uint32_t mboot_addr)
    ; Subtract 8 bytes first so stack stays 16-byte aligned before call
    sub esp, 8
    push ebx                    ; arg 2: pointer to multiboot_info_t
    push eax                    ; arg 1: bootloader magic (0x2BADB002)
    call kmain

.hang:
    cli
    hlt
    jmp .hang
