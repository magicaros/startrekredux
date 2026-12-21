CC      := gcc
HOST_CC := gcc
LD      := ld
AS      := nasm
QEMU    := qemu-system-i386

ifeq ($(RELEASE),1)
BUILD_DIR   := build/release
else
BUILD_DIR   := build
endif
ISO_DIR     := $(BUILD_DIR)/isodir
KERNEL      := $(BUILD_DIR)/kernel.elf
ISO_IMAGE   := $(BUILD_DIR)/star_trek.iso
ROM_SRC     := assets/quadra.rom
DISK_SRC    := assets/macos81.img

MUSASHI_DIR  := src/cpu/musashi
M68KMAKE     := build/host/m68kmake
M68KOPS_C    := $(MUSASHI_DIR)/m68kops.c
M68KOPS_H    := $(MUSASHI_DIR)/m68kops.h

GCC_INC := $(shell $(CC) -m32 -print-file-name=include)

CFLAGS  := -m32 -march=i486 -mno-mmx -mno-sse -mno-sse2 -mno-3dnow \
           -ffreestanding -fno-pic -fno-pie -fno-stack-protector \
           -nostdlib -nostdinc -isystem $(GCC_INC) -Isrc -I$(MUSASHI_DIR) \
           -O2 -Wall -Wextra
ifeq ($(RELEASE),1)
CFLAGS  += -DRELEASE_BUILD
endif
ASFLAGS := -f elf32
LDFLAGS := -m elf_i386 -T linker.ld

ASM_SRCS := src/boot/boot.asm \
            src/boot/isr.asm \
            src/libc/setjmp.asm

C_SRCS   := src/kernel.c \
            src/boot/gdt_idt.c \
            src/libc/string.c \
            src/libc/stdio.c \
            src/libc/div64.c \
            src/drivers/serial.c \
            src/drivers/vesa.c \
            src/drivers/pci.c \
            src/drivers/rtc.c \
            src/drivers/ps2.c \
            src/drivers/ide.c \
            src/drivers/ahci.c \
            src/drivers/sound.c \
            src/drivers/via_ac97.c \
            src/drivers/rtl8139.c \
            src/mac/memory.c \
            src/mac/rom_patches.c \
            src/mac/traps.c \
            src/mac/time_mgr.c \
            src/mac/gestalt.c \
            src/mac/nubus_video.c \
            src/mac/video_driver.c \
            src/mac/via_timer.c \
            src/mac/disk_driver.c \
            src/mac/audio_driver.c \
            src/mac/ether_driver.c \
            src/mac/adb_bridge.c \
            $(MUSASHI_DIR)/m68kcpu.c \
            $(M68KOPS_C) \
            $(MUSASHI_DIR)/m68kdasm.c \
            $(MUSASHI_DIR)/softfloat/softfloat.c

OBJS := $(patsubst src/%.asm,$(BUILD_DIR)/%.o,$(ASM_SRCS)) \
        $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(C_SRCS))

.PHONY: all kernel.elf iso disk run clean

all: $(KERNEL)

kernel.elf: $(KERNEL)

# Build m68kmake with the host 64-bit compiler
$(M68KMAKE): $(MUSASHI_DIR)/m68kmake.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -O2 -Wall -Wextra -Wno-unused-result -Wno-type-limits $< -o $@

# Generate m68kops.c and m68kops.h from m68k_in.c
$(M68KOPS_C) $(M68KOPS_H): $(M68KMAKE) $(MUSASHI_DIR)/m68k_in.c
	$(M68KMAKE) $(MUSASHI_DIR) $(MUSASHI_DIR)/m68k_in.c

# Ensure generated headers exist before compiling Musashi C sources
$(BUILD_DIR)/cpu/musashi/m68kcpu.o: $(M68KOPS_H)
$(BUILD_DIR)/cpu/musashi/m68kops.o: $(M68KOPS_C) $(M68KOPS_H)

$(BUILD_DIR)/%.o: src/%.asm
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) $< -o $@

$(BUILD_DIR)/cpu/musashi/%.o: src/cpu/musashi/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Wno-unused-variable -Wno-unused-parameter -Wno-sign-compare -Wno-implicit-fallthrough -c $< -o $@

$(BUILD_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(KERNEL): $(OBJS) linker.ld
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

iso: $(ISO_IMAGE)

$(ISO_IMAGE): $(KERNEL) iso/boot/grub/grub.cfg $(ROM_SRC)
	@rm -rf $(ISO_DIR)
	@mkdir -p $(ISO_DIR)/boot/grub
	cp iso/boot/grub/grub.cfg $(ISO_DIR)/boot/grub/grub.cfg
	cp $(KERNEL) $(ISO_DIR)/boot/kernel.elf
	cp $(ROM_SRC) $(ISO_DIR)/boot/quadra.rom
	@if [ -f $(DISK_SRC) ]; then \
		DISK_BYTES=$$(stat -c%s "$(DISK_SRC)"); \
		if [ "$$DISK_BYTES" -le 67108864 ] || [ "$(BUNDLE_RAMDISK)" = "1" ]; then \
			echo "Bundling optional Mac OS RAM disk image: $(DISK_SRC)"; \
			cp $(DISK_SRC) $(ISO_DIR)/boot/macos81.img; \
		else \
			echo "Skipping $(DISK_SRC) ($$((DISK_BYTES / 1048576)) MB > 64 MB RAM disk limit; pass via -hda $(DISK_SRC) or set BUNDLE_RAMDISK=1)"; \
		fi; \
	fi
	grub-mkrescue -d /usr/lib/grub/i386-pc -o $(ISO_IMAGE) $(ISO_DIR)

disk: $(BUILD_DIR)/hdd.img

$(BUILD_DIR)/hdd.img:
	@mkdir -p $(BUILD_DIR)
	dd if=/dev/zero of=$@ bs=1M count=256 status=none
	hformat -l "Mac OS 8.1" $@
	@echo "Created 256 MB HFS disk image: $@"

run: $(ISO_IMAGE)
	$(QEMU) -m 256M -cdrom $(ISO_IMAGE) -device sb16 -serial stdio

clean:
	rm -rf $(BUILD_DIR) $(M68KOPS_C) $(M68KOPS_H)
