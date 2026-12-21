; Multiboot1 header constants
MB_MAGIC    equ 0x1BADB002
MB_ALIGN    equ 1 << 0          ; Align loaded modules on page boundaries
MB_MEMINFO  equ 1 << 1          ; Provide memory map
MB_VIDMODE  equ 1 << 2          ; Request VESA Linear Framebuffer
MB_FLAGS    equ MB_ALIGN | MB_MEMINFO | MB_VIDMODE
MB_CHECKSUM equ -(MB_MAGIC + MB_FLAGS)

; Multiboot1 info struct constants/offsets
MB_BOOTLOADER_MAGIC equ 0x2BADB002
MBI_FLAGS_OFF       equ 0
MBI_FB_ADDR_LO      equ 88
MBI_FB_ADDR_HI      equ 92
MBI_FB_PITCH        equ 96
MBI_FB_WIDTH        equ 100
MBI_FB_HEIGHT       equ 104
MBI_FB_BPP          equ 108
MBI_FB_TYPE         equ 109
MBI_FB_INFO_BIT     equ (1 << 12)
MBI_FB_TYPE_RGB     equ 1
MBI_COPY_BASE_SIZE  equ 88      ; Legacy Multiboot1 struct size before FB fields
MBI_TOTAL_SIZE      equ 116     ; Full Multiboot1 struct size with FB fields

; Desired VESA graphics mode (800x600x32 fits in 2 MB / 4 MB 1990s VESA 2.0 cards)
VESA_WIDTH  equ 800
VESA_HEIGHT equ 600
VESA_BPP    equ 32

; Low-memory (< 1 MB) conventional RAM workspace for 16-bit real-mode VBE INT 10h
RM_BASE       equ 0x5000        ; 16-bit trampoline code + GDT/IDTR (up to 2 KB)
VBE_INFO_BUF  equ 0x5800        ; 512-byte VbeInfoBlock
VBE_MODE_BUF  equ 0x5A00        ; 256-byte ModeInfoBlock
VBE_RES_MODE  equ 0x5C00        ; uint16_t: selected VBE mode number
VBE_RES_PITCH equ 0x5C02        ; uint16_t: bytes per scanline
VBE_RES_W     equ 0x5C04        ; uint16_t: width
VBE_RES_H     equ 0x5C06        ; uint16_t: height
VBE_RES_BPP   equ 0x5C08        ; uint8_t:  bits per pixel (32 or 16)
VBE_RES_OK    equ 0x5C09        ; uint8_t:  1 if VBE mode set succeeded
VBE_RES_VER   equ 0x5C0A        ; uint16_t: VBE version (e.g. 0x0200 / 0x0300)
VBE_RES_ADDR  equ 0x5C0C        ; uint32_t: PhysBasePtr (LFB address)
RM_STACK_TOP  equ 0x6FF0        ; Real-mode stack (0x6000-0x6FF0)

%define RM_ADDR(lbl) (RM_BASE + ((lbl) - rm_trampoline_start))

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

align 4
saved_magic:
    resd 1
saved_mbi:
    resd 1
saved_esp:
    resd 1
vbe_mbi_copy:
    resb MBI_TOTAL_SIZE

section .text
[bits 32]
global _start
extern kmain

_start:
    cli                         ; Disable interrupts until IDT is configured

    ; Set up 16-byte aligned 16 KB stack
    mov esp, stack_top
    and esp, 0xFFFFFFF0

    ; Validate Multiboot1 magic & info pointer before inspecting framebuffer info
    cmp eax, MB_BOOTLOADER_MAGIC
    jne call_kmain
    test ebx, ebx
    jz call_kmain

    ; If bootloader (GRUB2/QEMU/86Box) already set up an RGB LFB, leave it untouched
    test dword [ebx + MBI_FLAGS_OFF], MBI_FB_INFO_BIT
    jz .vbe_fallback
    cmp byte [ebx + MBI_FB_TYPE], MBI_FB_TYPE_RGB
    jne .vbe_fallback
    cmp dword [ebx + MBI_FB_ADDR_LO], 0
    jne call_kmain

.vbe_fallback:
    ; Save bootloader state across real-mode VBE transition
    mov [saved_magic], eax
    mov [saved_mbi], ebx
    mov [saved_esp], esp

    ; Copy self-contained 16-bit real-mode VBE trampoline to 0x00005000 (< 1 MB)
    cld
    mov esi, rm_trampoline_start
    mov edi, RM_BASE
    mov ecx, rm_trampoline_end - rm_trampoline_start
    rep movsb

    ; Zero VBE result scratch struct at 0x5C00 (32 bytes)
    xor eax, eax
    mov edi, VBE_RES_MODE
    mov ecx, 8
    rep stosd

    ; Load trampoline GDT (has 32-bit and 16-bit flat code/data segments)
    lgdt [RM_ADDR(rm_gdtr)]
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    jmp 0x08:RM_ADDR(pm32_trampoline)

vbe_after_rm:
    ; Restore 32-bit kernel stack and Multiboot arguments
    mov esp, [saved_esp]
    mov eax, [saved_magic]
    mov ebx, [saved_mbi]

    ; If real-mode VBE mode set failed, proceed with original MBI
    cmp byte [VBE_RES_OK], 1
    jne call_kmain

    ; Copy base Multiboot1 struct (88 bytes) into safe .bss buffer so we never
    ; overrun a shorter GRUB4DOS multiboot_info struct, then populate FB fields
    cld
    mov esi, ebx
    mov edi, vbe_mbi_copy
    mov ecx, MBI_COPY_BASE_SIZE
    rep movsb

    xor eax, eax
    mov ecx, (MBI_TOTAL_SIZE - MBI_COPY_BASE_SIZE)
    rep stosb

    ; Mark framebuffer info valid (bit 12) and type = 1 (RGB)
    or dword [vbe_mbi_copy + MBI_FLAGS_OFF], MBI_FB_INFO_BIT

    mov eax, [VBE_RES_ADDR]
    mov [vbe_mbi_copy + MBI_FB_ADDR_LO], eax
    mov dword [vbe_mbi_copy + MBI_FB_ADDR_HI], 0

    movzx eax, word [VBE_RES_PITCH]
    mov [vbe_mbi_copy + MBI_FB_PITCH], eax

    movzx eax, word [VBE_RES_W]
    mov [vbe_mbi_copy + MBI_FB_WIDTH], eax

    movzx eax, word [VBE_RES_H]
    mov [vbe_mbi_copy + MBI_FB_HEIGHT], eax

    mov al, [VBE_RES_BPP]
    mov [vbe_mbi_copy + MBI_FB_BPP], al
    mov byte [vbe_mbi_copy + MBI_FB_TYPE], MBI_FB_TYPE_RGB

    ; Point EBX at the updated Multiboot info struct and restore EAX magic
    mov ebx, vbe_mbi_copy
    mov eax, [saved_magic]

call_kmain:
    ; Initialize x87 FPU cleanly (clear CR0.EM/TS, set CR0.MP/NE, FNINIT)
    ; Preserve EAX (Multiboot magic) and EBX (mbi pointer)!
    mov ecx, cr0
    and ecx, 0xFFFFFFF3         ; Clear EM (bit 2) and TS (bit 3)
    or  ecx, 0x00000022         ; Set MP (bit 1) and NE (bit 5)
    mov cr0, ecx
    fninit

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

; =============================================================================
; Relocatable PM32 -> PM16 -> RM16 (VBE INT 10h) -> PM32 Trampoline
; Copied to RM_BASE (0x00005000) before execution. A20 remains enabled.
; =============================================================================
align 16
rm_trampoline_start:

[bits 32]
pm32_trampoline:
    ; Transition to 16-bit protected mode code segment (selector 0x18)
    jmp 0x18:RM_ADDR(pm16_entry)

[bits 16]
pm16_entry:
    ; Load 16-bit data segment descriptors (64 KB limit, real-mode compatible)
    mov ax, 0x20
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Restore real-mode BIOS IVT (0x0000:0x0000, limit 0x03FF)
    lidt [RM_ADDR(rm_idtr)]

    ; Clear CR0.PE (bit 0) to enter 16-bit real mode (A20 stays enabled)
    mov eax, cr0
    and eax, 0xFFFFFFFE
    mov cr0, eax

    ; Far jump flushes prefetch queue and loads real-mode CS = 0x0000
    jmp 0x0000:RM_ADDR(rm16_entry)

rm16_entry:
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov sp, RM_STACK_TOP
    cld

    ; Zero VbeInfoBlock (512 bytes) and request VBE 2.0+ info ("VBE2")
    mov di, VBE_INFO_BUF
    mov cx, 256
    rep stosw
    mov dword [VBE_INFO_BUF], 0x32454256    ; "VBE2"

    ; VBE 00h: Get Controller Information
    mov ax, 0x4F00
    mov di, VBE_INFO_BUF
    int 0x10
    xor dx, dx
    mov ds, dx
    mov es, dx
    cmp ax, 0x004F
    jne .rm_done
    cmp dword [VBE_INFO_BUF], 0x41534556    ; "VESA"
    jne .rm_done

    mov ax, [VBE_INFO_BUF + 4]              ; VbeVersion
    mov [VBE_RES_VER], ax

    ; Load far pointer VideoModePtr (offset @ +14, segment @ +16) into FS:SI
    mov si, [VBE_INFO_BUF + 14]
    mov ax, [VBE_INFO_BUF + 16]
    mov fs, ax
    mov bp, 512                             ; Cap scan to 512 modes for safety

.mode_loop:
    mov cx, [fs:si]
    cmp cx, 0xFFFF
    je .mode_scan_done
    add si, 2

    ; Preserve iterator state across BIOS INT 10h
    push fs
    push si
    push bp
    push cx

    ; Zero ModeInfoBlock (256 bytes)
    xor ax, ax
    mov es, ax
    mov di, VBE_MODE_BUF
    mov cx, 128
    rep stosw

    ; Reload mode number from stack top and call VBE 01h: Get Mode Info
    mov bx, sp
    mov cx, [bx]
    mov ax, 0x4F01
    mov di, VBE_MODE_BUF
    int 0x10

    xor dx, dx
    mov ds, dx
    mov es, dx
    cmp ax, 0x004F
    jne .next_mode

    ; Require: supported (bit 0) + graphics (bit 4) + LFB available (bit 7)
    mov ax, [VBE_MODE_BUF + 0]
    and ax, 0x0091
    cmp ax, 0x0091
    jne .next_mode

    ; Require Direct Color memory model (6)
    cmp byte [VBE_MODE_BUF + 27], 6
    jne .next_mode

    ; Require 800x600 resolution
    cmp word [VBE_MODE_BUF + 18], VESA_WIDTH
    jne .next_mode
    cmp word [VBE_MODE_BUF + 20], VESA_HEIGHT
    jne .next_mode

    ; Require non-zero physical LFB base address
    cmp dword [VBE_MODE_BUF + 40], 0
    je .next_mode

    ; Check BitsPerPixel: prefer 32-bpp, accept 16-bpp as fallback
    mov al, [VBE_MODE_BUF + 25]
    cmp al, 32
    je .save_mode
    cmp al, 16
    jne .next_mode
    cmp byte [VBE_RES_BPP], 0               ; Already have a fallback?
    jne .next_mode

.save_mode:
    mov bx, sp
    mov dx, [bx]                            ; Mode number
    mov [VBE_RES_MODE], dx
    mov [VBE_RES_BPP], al
    mov ax, [VBE_MODE_BUF + 18]
    mov [VBE_RES_W], ax
    mov ax, [VBE_MODE_BUF + 20]
    mov [VBE_RES_H], ax

    ; Pitch: prefer VBE 3.0 LinBytesPerScanLine (+50) if available, else +16
    mov ax, [VBE_MODE_BUF + 16]
    cmp word [VBE_RES_VER], 0x0300
    jb .pitch_ready
    mov dx, [VBE_MODE_BUF + 50]
    test dx, dx
    jz .pitch_ready
    mov ax, dx
.pitch_ready:
    mov [VBE_RES_PITCH], ax

    mov eax, [VBE_MODE_BUF + 40]            ; PhysBasePtr
    mov [VBE_RES_ADDR], eax

    ; If we found 800x600x32, stop scanning immediately
    cmp byte [VBE_RES_BPP], 32
    jne .next_mode
    add sp, 8                               ; Drop saved cx, bp, si, fs
    jmp .mode_scan_done

.next_mode:
    pop cx
    pop bp
    pop si
    pop fs
    dec bp
    jnz .mode_loop

.mode_scan_done:
    mov bx, [VBE_RES_MODE]
    test bx, bx
    jz .rm_done

    ; VBE 02h: Set VBE Mode with bit 14 (0x4000) for Linear Framebuffer
    mov ax, 0x4F02
    or  bx, 0x4000
    int 0x10
    xor dx, dx
    mov ds, dx
    mov es, dx
    cmp ax, 0x004F
    jne .rm_done
    mov byte [VBE_RES_OK], 1

.rm_done:
    cli
    xor ax, ax
    mov ds, ax
    lgdt [RM_ADDR(rm_gdtr)]

    ; Re-enter 32-bit protected mode (CR0.PE = 1)
    mov eax, cr0
    or  eax, 1
    mov cr0, eax
    jmp 0x08:RM_ADDR(pm32_return)

[bits 32]
pm32_return:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Return to high-memory kernel entry in .text
    mov eax, vbe_after_rm
    jmp eax

align 8
rm_gdt:
    dq 0x0000000000000000       ; 0x00: Null descriptor
    dq 0x00CF9A000000FFFF       ; 0x08: 32-bit Code (base=0, limit=4GB)
    dq 0x00CF92000000FFFF       ; 0x10: 32-bit Data (base=0, limit=4GB)
    dq 0x00009A000000FFFF       ; 0x18: 16-bit Code (base=0, limit=64KB)
    dq 0x000092000000FFFF       ; 0x20: 16-bit Data (base=0, limit=64KB)
rm_gdt_end:

rm_gdtr:
    dw rm_gdt_end - rm_gdt - 1
    dd RM_ADDR(rm_gdt)

rm_idtr:
    dw 0x03FF                   ; Real-mode IVT limit (256 * 4 - 1)
    dd 0x00000000               ; Real-mode IVT base (0x00000000)

rm_trampoline_end:
