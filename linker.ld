ENTRY(_start)

SECTIONS
{
    /* Place the kernel at 1 MB physical address */
    . = 0x00100000;
    _kernel_start = .;

    /* Multiboot1 header MUST appear within the first 8 KB and be 4-byte aligned */
    .multiboot ALIGN(4) :
    {
        KEEP(*(.multiboot))
    }

    .text ALIGN(4K) :
    {
        *(.text*)
    }

    .rodata ALIGN(4K) :
    {
        *(.rodata*)
    }

    .data ALIGN(4K) :
    {
        *(.data*)
    }

    .bss ALIGN(4K) :
    {
        *(COMMON)
        *(.bss*)
    }

    _kernel_end = .;
}
