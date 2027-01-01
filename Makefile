CC              := clang
LD_EFI          := lld-link
LD_KERNEL       := ld.lld
NASM            := nasm

BOOT_CFLAGS     := -target x86_64-pc-windows-msvc -ffreestanding -fno-stack-protector -fshort-wchar -mno-red-zone -Wall -Wextra
KERNEL_CFLAGS   := -target x86_64-unknown-none-elf -ffreestanding -fno-stack-protector -fno-pic -mno-red-zone -Wall -Wextra
NASMFLAGS       := -f elf64

USER_CFLAGS     := -target x86_64-unknown-none-elf -ffreestanding -fno-stack-protector \
		-fno-pic -mno-red-zone -mcmodel=large -fno-builtin \
		-fno-asynchronous-unwind-tables -fno-unwind-tables \
		-Wall -Wextra -Werror -O2 -Icommon -Iuser/include
USER_LIB_SRCS   := user/lib/syscall.c user/lib/string.c user/lib/stdlib.c user/lib/stdio.c user/lib/va_arg.c
USER_LIB_SRCS   += user/lib/ctype.c user/lib/convert.c user/lib/algorithm.c user/lib/errors.c
USER_LIB_SRCS   += user/lib/stream.c user/lib/scan.c
USER_LIB_SRCS   += user/lib/dirent.c user/lib/env.c user/lib/time.c
USER_LIB_SRCS   += user/lib/socket.c user/lib/dlfcn.c
USER_LIB_OBJS   := $(patsubst user/lib/%.c,build/user/lib/%.o,$(USER_LIB_SRCS))
USER_LIB_OBJS   += build/libm/floatscan.o build/libm/scalbn.o build/libm/scalbnl.o \
                   build/libm/fabsl.o build/libm/copysignl.o build/libm/fmodl.o
SDK_HEADERS := $(wildcard user/include/*.h user/include/sys/*.h)
USER_PROGS      := init sh ls cat echo mkdir rm dmesg ps top free uname cp mv touch grep cfe cc
USER_PROGS      += net ping resolve restrict
USER_ELFS       := $(patsubst %,build/user/%.elf,$(USER_PROGS))
empty :=
space := $(empty) $(empty)
comma := ,

EFI_LDFLAGS     := /subsystem:efi_application /entry:efi_main /nodefaultlib /timestamp:0 /out:image/EFI/BOOT/BOOTX64.EFI
KERNEL_LDFLAGS  := -nostdlib -static -z max-page-size=0x1000 -T kernel/linker.ld

OVMF_CODE       := /usr/share/edk2/x64/OVMF_CODE.4m.fd
OVMF_VARS_SRC   := /usr/share/edk2/x64/OVMF_VARS.4m.fd
OVMF_VARS_DST   := build/OVMF_VARS.4m.fd

BOOT_OBJS := \
		build/main.obj \
		build/config.obj \
		build/menu.obj \
		build/elf.obj \
		build/chkstk.obj

MATH_DIR := kernel/tcc/math
MATH_OBJS := $(patsubst $(MATH_DIR)/musl/%.c,build/math/%.o,$(wildcard $(MATH_DIR)/musl/*.c)) \
             build/math/classify.o

KERNEL_OBJS := \
		kernel/kernel.o \
		kernel/framebuffer.o \
		kernel/console.o \
		kernel/memory_map.o \
		kernel/pmm.o \
		kernel/vmm.o \
		kernel/space.o \
		kernel/process.o \
		kernel/pipe.o \
		kernel/usercopy.o \
		kernel/userelf.o \
		kernel/gdt.o \
		kernel/gdt_asm.o \
		kernel/idt.o \
		kernel/interrupts.o \
		kernel/keyboard.o \
		kernel/xhci.o \
		kernel/shell.o \
		kernel/panic.o \
		kernel/klog.o \
		kernel/power.o \
		kernel/rtc.o \
		kernel/crashlog.o \
		kernel/kheap.o \
		kernel/pci.o \
		kernel/e1000.o \
		kernel/rtl8125.o \
		kernel/net.o \
		kernel/pic.o \
		kernel/pit.o \
		kernel/exceptions.o \
		kernel/isr_stubs.o \
		kernel/ahci.o \
		kernel/nvme.o \
		kernel/block.o \
		kernel/partition.o \
		kernel/fat32.o \
		kernel/vfs.o \
		kernel/sysfs.o \
		kernel/tmpfs.o \
		kernel/ext2.o \
		kernel/vfs_fat32.o \
		kernel/task.o \
		kernel/task_switch.o \
		kernel/sched.o \
		kernel/sync.o \
		kernel/storage.o \
		kernel/syscall.o \
		kernel/sysfile.o \
		kernel/acpi.o \
		kernel/tcc_shell.o

LWIP := vendor/lwip/src
LWIP_FLAGS := -Ikernel/lwip -I$(LWIP)/include
LWIP_SRC := $(wildcard $(LWIP)/core/*.c $(LWIP)/core/ipv4/*.c $(LWIP)/netif/*.c)
LWIP_OBJS := $(LWIP_SRC:.c=.o)
KERNEL_OBJS += kernel/netlib.o kernel/sockets.o $(LWIP_OBJS)
kernel/netlib.o kernel/sockets.o: kernel/%.o: kernel/%.c kernel/sockets.h kernel/lwip/lwipopts.h common/cfos_abi.h | build
	$(CC) $(KERNEL_CFLAGS) $(LWIP_FLAGS) -O2 -c $< -o $@
$(LWIP_OBJS): %.o: %.c kernel/lwip/lwipopts.h kernel/lwip/arch/cc.h | build
	$(CC) $(KERNEL_CFLAGS) $(LWIP_FLAGS) -O2 -c $< -o $@
.DEFAULT_GOAL := all

.PHONY: all build bootloader kernel run clean rebuild tap-up disk disk-rebuild disk-clean

all: build bootloader kernel user-progs

# Force recompilation even when objects from a regular build already exist.
.PHONY: check-werror
check-werror:
	$(MAKE) -B BOOT_CFLAGS="$(BOOT_CFLAGS) -Werror" \
		KERNEL_CFLAGS="$(KERNEL_CFLAGS) -Werror" NASMFLAGS="$(NASMFLAGS) -Werror" all build/kernel-users.o $(ACCOUNT_ELFS)

build:
		mkdir -p build build/user/lib image/EFI/BOOT image/EFI/COREFORGE image/EFI/COREFORGE/KERNELS image/EFI/COREFORGE/ENTRIES

.PHONY: user-progs
user-progs: $(USER_ELFS) build/libc-test.elf

build/user/crt0.o: user/crt0.asm | build
	$(NASM) $(NASMFLAGS) $< -o $@

build/user/lib/%.o: user/lib/%.c $(SDK_HEADERS) common/cfos_abi.h Makefile | build
	$(CC) $(USER_CFLAGS) -Os -ffunction-sections -fdata-sections -c $< -o $@

build/libc.a: $(USER_LIB_OBJS)
	llvm-ar rcs $@.tmp $(USER_LIB_OBJS)
	mv $@.tmp $@

build/user/ps.elf build/user/top.elf build/user/free.elf build/user/uname.elf: build/user/sysinfo.elf
	cp $< $@

build/user/ping.elf build/user/resolve.elf: build/user/net.elf
	cp $< $@

build/user/cp.elf build/user/mv.elf build/user/touch.elf build/user/grep.elf: build/user/filetools.elf
	cp $< $@

build/user/cfe.elf: kernel/cfe.c kernel/cfe.h kernel/cfe_config.c
build/user/%.elf: user/%.c build/user/crt0.o build/libc.a user/user.ld | build
	$(CC) $(USER_CFLAGS) -c $< -o build/user/$*.o
	$(LD_KERNEL) --gc-sections -static -nostdlib -z max-page-size=0x1000 -T user/user.ld \
		-o $@ build/user/crt0.o build/user/$*.o build/libc.a

build/libc-test.elf: tests/libc.c build/user/crt0.o build/libc.a user/user.ld | build
	$(CC) $(USER_CFLAGS) -c $< -o build/libc-test.o
	$(LD_KERNEL) -static -nostdlib -z max-page-size=0x1000 -T user/user.ld \
		-o $@ build/user/crt0.o build/libc-test.o build/libc.a

build/workers.elf build/nettest.elf build/proctest.elf build/ext2_user.elf build/account_probe.elf: build/%.elf: tests/%.c build/user/crt0.o build/libc.a user/user.ld | build
	$(CC) $(USER_CFLAGS) -c $< -o build/$*.o
	$(LD_KERNEL) -static -nostdlib -z max-page-size=0x1000 -T user/user.ld \
		-o $@ build/user/crt0.o build/$*.o build/libc.a

bootloader: image/EFI/BOOT/BOOTX64.EFI

kernel: image/EFI/COREFORGE/KERNELS/KERNEL.ELF

$(OVMF_VARS_DST): | build
		cp $(OVMF_VARS_SRC) $(OVMF_VARS_DST)

build/main.obj: bootloader/main.c bootloader/efi.h bootloader/config.h bootloader/menu.h bootloader/elf.h common/bootinfo.h | build
		$(CC) $(BOOT_CFLAGS) -c bootloader/main.c -o $@

build/config.obj: bootloader/config.c bootloader/config.h bootloader/efi.h | build
		$(CC) $(BOOT_CFLAGS) -c bootloader/config.c -o $@

build/menu.obj: bootloader/menu.c bootloader/menu.h bootloader/config.h bootloader/efi.h | build
		$(CC) $(BOOT_CFLAGS) -c bootloader/menu.c -o $@

build/elf.obj: bootloader/elf.c bootloader/elf.h bootloader/efi.h | build
		$(CC) $(BOOT_CFLAGS) -c bootloader/elf.c -o $@

build/chkstk.obj: bootloader/chkstk.c | build
		$(CC) $(BOOT_CFLAGS) -c bootloader/chkstk.c -o $@

image/EFI/BOOT/BOOTX64.EFI: $(BOOT_OBJS)
		$(LD_EFI) $(EFI_LDFLAGS) $(BOOT_OBJS)

kernel/klog.o: kernel/klog.c kernel/klog.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/rtc.o: kernel/rtc.c kernel/rtc.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/sysfs.o: kernel/sysfs.c kernel/sysfs.h kernel/vfs.h kernel/rtc.h common/version.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/tmpfs.o: kernel/tmpfs.c kernel/sysfs.h kernel/vfs.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/ext2.o: kernel/ext2.c kernel/ext2_tx.h kernel/partition.h kernel/sysfs.h kernel/vfs.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/power.o: kernel/power.c kernel/power.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/kernel.o: kernel/kernel.c kernel/gdt.h kernel/task.h kernel/sched.h kernel/interrupts.h kernel/vfs.h kernel/vfs_fat32.h kernel/vmm.h kernel/pmm.h kernel/memory_map.h common/bootinfo.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/kernel.c -o $@

ROTATE180 ?= 0
ifneq ($(filter 0 1,$(ROTATE180)),$(ROTATE180))
$(error ROTATE180 must be 0 or 1)
endif
.PHONY: check-rotation
build/rotation.h: check-rotation | build
	@echo '#define CFOS_ROTATE180 $(ROTATE180)' | cmp -s - $@ || echo '#define CFOS_ROTATE180 $(ROTATE180)' > $@
kernel/framebuffer.o: kernel/framebuffer.c build/rotation.h | build
		$(CC) $(KERNEL_CFLAGS) -O2 -include build/rotation.h -c kernel/framebuffer.c -o $@

kernel/console.o: kernel/console.c kernel/font.h | build
		$(CC) $(KERNEL_CFLAGS) -O2 -c kernel/console.c -o $@
kernel/console.o kernel/shell.o build/user/sh.elf: common/rotation.h
kernel/shell.o build/user/sh.elf: common/clear.h
kernel/kernel.o build/kernel-users.o: kernel/power.h kernel/klog.h kernel/block.h

kernel/memory_map.o: kernel/memory_map.c kernel/memory_map.h common/bootinfo.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/memory_map.c -o $@

kernel/pmm.o: kernel/pmm.c kernel/pmm.h kernel/interrupts.h kernel/memory_map.h common/bootinfo.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/pmm.c -o $@

kernel/vmm.o: kernel/vmm.c kernel/vmm.h kernel/pmm.h kernel/memory_map.h kernel/interrupts.h common/bootinfo.h | build
	$(CC) $(KERNEL_CFLAGS) -c kernel/vmm.c -o $@

kernel/space.o: kernel/space.c kernel/space.h kernel/vmm.h kernel/pmm.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/sched.o kernel/process.o kernel/syscall.o kernel/sysfs.o: kernel/process.h kernel/space.h kernel/task.h kernel/sched.h
$(filter kernel/%.o,$(KERNEL_OBJS)): common/cfos_abi.h kernel/task.h kernel/console.h kernel/framebuffer.h
kernel/shell.o kernel/keyboard.o kernel/sockets.o: kernel/process.h
kernel/process.o: kernel/process.c kernel/interrupts.h kernel/vfs.h kernel/syscall.h kernel/usercopy.h kernel/userelf.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/pipe.o: kernel/pipe.c kernel/pipe.h kernel/sched.h kernel/task.h kernel/interrupts.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/usercopy.o: kernel/usercopy.c kernel/usercopy.h kernel/space.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/userelf.o: kernel/userelf.c kernel/userelf.h kernel/space.h kernel/vfs.h kernel/storage.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/kernel.o build/kernel-users.o: common/version.h
kernel/kernel.o: kernel/process.h kernel/syscall.h
kernel/sysfile.o: kernel/sysfile.c kernel/syscall.h kernel/process.h kernel/usercopy.h kernel/vfs.h kernel/sync.h kernel/task.h kernel/sched.h kernel/keyboard.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/gdt.o: kernel/gdt.c kernel/gdt.h | build
	$(CC) $(KERNEL_CFLAGS) -c kernel/gdt.c -o $@

kernel/gdt_asm.o: kernel/gdt_asm.asm | build
	$(NASM) $(NASMFLAGS) kernel/gdt_asm.asm -o $@

kernel/idt.o: kernel/idt.c | build
	$(CC) $(KERNEL_CFLAGS) -c kernel/idt.c -o $@

kernel/interrupts.o: kernel/interrupts.c kernel/interrupts.h kernel/sched.h kernel/task.h kernel/syscall.h kernel/gdt.h kernel/space.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/interrupts.c -o $@

kernel/keyboard.o: kernel/keyboard.c kernel/keyboard.h kernel/interrupts.h kernel/sched.h kernel/task.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/keyboard.c -o $@
kernel/kernel.o kernel/shell.o: kernel/xhci.h kernel/keyboard.h
kernel/xhci.o: kernel/xhci.c kernel/xhci.h kernel/keyboard.h kernel/pci.h kernel/pmm.h kernel/vmm.h | build
	$(CC) $(KERNEL_CFLAGS) -O2 -c $< -o $@

kernel/shell.o: kernel/shell.c kernel/task.h kernel/sched.h kernel/interrupts.h kernel/vfs.h kernel/vfs_fat32.h kernel/fat32.h kernel/pmm.h kernel/vmm.h common/bootinfo.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/shell.c -o $@

kernel/panic.o: kernel/panic.c | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/panic.c -o $@

kernel/crashlog.o: kernel/crashlog.c | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/crashlog.c -o $@

kernel/kheap.o: kernel/kheap.c kernel/kheap.h kernel/interrupts.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/kheap.c -o $@

kernel/nvme.o: kernel/nvme.c kernel/nvme.h kernel/pci.h kernel/block.h kernel/storage.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/rtl8125.o: kernel/rtl8125.c kernel/rtl8125.h kernel/pci.h kernel/vmm.h | build
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/pci.o: kernel/pci.c kernel/pci.h kernel/interrupts.h kernel/vmm.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/pci.c -o $@

kernel/e1000.o: kernel/e1000.c | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/e1000.c -o $@

kernel/net.o: kernel/net.c | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/net.c -o $@

kernel/pic.o: kernel/pic.c | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/pic.c -o $@

kernel/pit.o: kernel/pit.c | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/pit.c -o $@

kernel/exceptions.o: kernel/exceptions.c kernel/exceptions.h kernel/interrupts.h kernel/sched.h kernel/task.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/exceptions.c -o $@

kernel/isr_stubs.o: kernel/isr_stubs.asm | build
		$(NASM) $(NASMFLAGS) kernel/isr_stubs.asm -o $@

kernel/kernel.o kernel/shell.o: kernel/ahci.h

kernel/ahci.o: kernel/ahci.c kernel/ahci.h kernel/pmm.h kernel/vmm.h kernel/pci.h kernel/block.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/ahci.c -o $@

kernel/block.o: kernel/block.c kernel/block.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/block.c -o $@

kernel/partition.o: kernel/partition.c kernel/partition.h kernel/block.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/partition.c -o $@

kernel/fat32.o: kernel/fat32.c kernel/fat32.h kernel/partition.h kernel/console.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/fat32.c -o $@

kernel/vfs.o: kernel/vfs.c kernel/vfs.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/vfs.c -o $@

kernel/vfs_fat32.o: kernel/vfs_fat32.c kernel/vfs_fat32.h kernel/vfs.h kernel/fat32.h kernel/partition.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/vfs_fat32.c -o $@

kernel/task.o: kernel/task.c kernel/task.h kernel/pmm.h kernel/vmm.h kernel/kheap.h kernel/sched.h kernel/interrupts.h kernel/gdt.h kernel/space.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/task.c -o $@

kernel/task_switch.o: kernel/task_switch.asm | build
		$(NASM) $(NASMFLAGS) kernel/task_switch.asm -o $@

kernel/sync.o kernel/storage.o kernel/sched.o: kernel/sync.h kernel/sched.h kernel/task.h kernel/interrupts.h
kernel/storage.o kernel/ahci.o kernel/vfs.o kernel/vfs_fat32.o kernel/fat32.o kernel/shell.o: kernel/storage.h
kernel/kernel.o kernel/shell.o kernel/tcc_shell.o: kernel/partition.h

kernel/sync.o kernel/storage.o: kernel/%.o: kernel/%.c | build
		$(CC) $(KERNEL_CFLAGS) -c $< -o $@

kernel/sched.o: kernel/sched.c | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/sched.c -o $@

kernel/syscall.o: kernel/syscall.c kernel/syscall.h kernel/task.h kernel/sched.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/syscall.c -o $@

kernel/acpi.o: kernel/acpi.c kernel/acpi.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/acpi.c -o $@

kernel/tcc_shell.o: kernel/tcc_shell.c kernel/shell.h kernel/process.h | build
		$(CC) $(KERNEL_CFLAGS) -c kernel/tcc_shell.c -o $@

# Keep musl's private headers and floating-point options local to libm.
build/math: | build
	mkdir -p $@

-include $(MATH_OBJS:.o=.d)
build/math/%.o: $(MATH_DIR)/musl/%.c Makefile | build/math
	$(CC) $(KERNEL_CFLAGS) -mcmodel=large -ffp-contract=off -MMD -MP -I$(MATH_DIR)/include -c $< -o $@

build/math/classify.o: $(MATH_DIR)/classify.c Makefile | build/math
	$(CC) $(KERNEL_CFLAGS) -mcmodel=large -MMD -MP -c $< -o $@

build/math/header.o: $(MATH_DIR)/header.asm $(MATH_DIR)/api.h | build/math
	$(NASM) $(NASMFLAGS) $< -o $@

# The installed compiler carries the same startup code and libc as host-built
# programs. libm exports ordinary C names, unlike cc's private math functions.
SDK_MATH := $(filter-out build/libm/floatscan.o,$(MATH_OBJS:build/math/%=build/libm/%))
-include build/libm/floatscan.d
-include $(SDK_MATH:.o=.d)
build/libm: | build
	mkdir -p $@
build/libm/%.o: $(MATH_DIR)/musl/%.c Makefile | build/libm
	$(CC) $(USER_CFLAGS) -Os -DCFOS_LIBM -ffp-contract=off -MMD -MP -I$(MATH_DIR)/include -c $< -o $@
build/libm/classify.o: $(MATH_DIR)/classify.c Makefile | build/libm
	$(CC) $(USER_CFLAGS) -Os -DCFOS_LIBM -MMD -MP -c $< -o $@
build/libm.a: $(SDK_MATH)
	llvm-ar rcs $@.tmp $^
	mv $@.tmp $@
build/cc_sdk.o: user/cc_sdk.asm build/user/crt0.o build/libc.a build/libm.a common/cfos_abi.h $(SDK_HEADERS) Makefile | build
	$(NASM) $(NASMFLAGS) -DHEADERS=$(subst $(space),$(comma),$(SDK_HEADERS:user/include/%=%)) $< -o $@
build/cc_io.o: user/cc_io.c common/cfos_abi.h $(SDK_HEADERS) | build
	$(CC) $(USER_CFLAGS) -c $< -o $@
CC_LIBS := build/tcc.o build/tcc_libc.o build/cc_sdk.o build/cc_io.o build/math/header.o $(MATH_OBJS)
build/user/cc.elf: user/cc.c $(MATH_DIR)/api.h $(MATH_DIR)/rename.h kernel/tcc/libtcc.h \
		build/user/crt0.o build/libc.a user/user.ld $(CC_LIBS) | build
	$(CC) $(USER_CFLAGS) -c $< -o build/user/cc.o
	$(LD_KERNEL) -static -nostdlib -z max-page-size=0x1000 -T user/user.ld \
		-o $@ build/user/crt0.o build/user/cc.o $(CC_LIBS) build/libc.a

# Embed libtcc (ONE_SOURCE), without the command-line driver and archive tools.
-include build/tcc.d build/tcc_libc.d

build/tcc.o: kernel/tcc/libtcc.c Makefile | build
	$(CC) $(KERNEL_CFLAGS) -Os -mcmodel=large -DCFOS_USER -DCONFIG_RUNMEM_RO=1 -MMD -MP \
		-Ikernel/tcc/freestanding -Ikernel/tcc -fcommon -DTCC_VERSION=\"0.9.27\" -c $< -o $@

build/tcc_libc.o: kernel/tcc/tcc_libc.c Makefile | build
	$(CC) $(KERNEL_CFLAGS) -mcmodel=large -MMD -MP -Ikernel/tcc -c $< -o $@

# A normal development boot must also work with just the ESP and a data disk.
# Keep the password-free fallback out of the account kernel.
build/boot-programs.o: kernel/boot_programs.asm $(USER_ELFS) Makefile | build
	$(NASM) $(NASMFLAGS) -DPROGRAMS=$(subst $(space),$(comma),$(USER_PROGS)) $< -o $@

image/EFI/COREFORGE/KERNELS/KERNEL.ELF: $(KERNEL_OBJS) build/boot-programs.o kernel/linker.ld
		$(LD_KERNEL) $(KERNEL_LDFLAGS) -o $@ $(KERNEL_OBJS) build/boot-programs.o

.PHONY: test-host test-qemu test-install install-image test-soak test-abi run-image
test-host: test-abi
test-abi: | build
	$(CC) -Wall -Wextra -Werror tests/abi.c -o build/$@
	./build/$@
IMAGE ?= build/coreforge.img
run-image: $(OVMF_VARS_DST)
	python3 scripts/cfos_image.py verify "$(IMAGE)"
	qemu-system-x86_64 -machine q35,accel=tcg -cpu max -m 512 -nic none \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=$(OVMF_VARS_DST) \
		-drive if=none,id=os,file="$(IMAGE)",format=raw,snapshot=on \
		-device ide-hd,drive=os,bus=ide.0,bootindex=1
install-image: all
	python3 scripts/cfos_image.py install "$(IMAGE)"
test-install: all
	python3 -B tests/install.py $(OVMF_CODE) $(OVMF_VARS_SRC)
.PHONY: test-release
test-release:
	python3 -B tests/install.py $(OVMF_CODE) $(OVMF_VARS_SRC) "$(RELEASE_DIR)"
test-qemu: test-install
test-soak:
	$(MAKE) test-stress STRESS_ROUNDS=65536
test-host: test-format test-console test-accounts-host test-ext2-host test-syscall test-vfs test-cfe test-fat32-rename test-fat32-growth \
	test-fat32-files test-fat32-lfn test-math-host test-ahci32
test-qemu: test-selfhost test-boot-menu test-usb test-boot-local test-accounts test-process test-space test-user test-sync test-wait test-interrupt-frame \
	test-task-switch test-scheduler test-vmm test-ahci64 test-tcc-math test-cc \
	test-panic test-shutdown test-reboot test-stress test-ext2
.PHONY: test-syscall test-vfs test-cfe test-fat32-rename test-fat32-growth test-fat32-files test-fat32-lfn
.PHONY: test-console test-format test-rtl8125
test-host: test-rtl8125
test-rtl8125: | build
	$(CC) -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/rtl8125.c -o build/$@
	./build/$@
test-format: | build
	$(CC) -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/format.c -o build/$@
	./build/$@

test-console: | build
	$(CC) -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/console.c kernel/console.c kernel/framebuffer.c -o build/$@
	./build/$@
test-cfe: | build
	$(CC) -O1 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/cfe.c kernel/fat32.c tests/host_storage.c -pthread -o build/$@
	./build/$@

test-fat32-rename: | build
	$(CC) -O1 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/fat32_rename.c kernel/fat32.c tests/host_storage.c -pthread -o build/$@
	./build/$@

test-fat32-growth: FAT_TEST := tests/fat32_growth.c
test-fat32-files: FAT_TEST := tests/fat32_overwrite.c
test-fat32-growth test-fat32-files: | build
	$(CC) -O1 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		$(FAT_TEST) kernel/fat32.c kernel/partition.c kernel/block.c tests/host_storage.c -pthread -o build/$@
	./build/$@

test-fat32-lfn: | build
	$(CC) -O1 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/fat32_lfn.c kernel/fat32.c tests/host_storage.c -pthread -o build/$@
	./build/$@

test-syscall: | build
	$(CC) -O2 -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all \
		tests/syscall.c kernel/syscall.c -o build/$@
	./build/$@

test-vfs: | build
	$(CC) -O1 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/vfs_fat32.c kernel/vfs.c kernel/vfs_fat32.c kernel/fat32.c tests/host_storage.c -pthread -o build/$@
	./build/$@

# Link each test into a separate kernel. QEMU's isa-debug-exit returns
# (value << 1) | 1, so only 33 (guest value 16) means success.
TEST_RAM_MIB ?= 8192
.PHONY: test-math test-math-host test-tcc-math
test-math: test-math-host test-tcc-math

test-math-host: $(MATH_OBJS) | build
	$(CC) -O2 -Wall -Wextra -Werror -fno-builtin -no-pie \
		tests/math.c $(MATH_OBJS) -lm -o build/$@
	./build/$@

test-tcc-math: TEST_SOURCE := tests/tcc_math.c

.PHONY: test-task-switch test-scheduler test-vmm test-ahci test-ahci32 test-ahci64
test-ahci: test-ahci32 test-ahci64

# The host test maps its fake PCI BAR and low DMA pool with MAP_32BIT.
test-ahci32: | build
	$(CC) -O2 -Wall -Wextra -Werror \
		-ffunction-sections -fdata-sections -Wl,--gc-sections \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/ahci32.c kernel/ahci.c tests/host_storage.c -pthread -o build/$@
	./build/$@

test-ahci64: TEST_SOURCE := tests/ahci64.c
test-ahci64: TEST_LDFLAGS := --wrap=pmm_alloc_page
test-ahci64: TEST_DISK := -drive if=none,id=testdisk,file=null-co://,format=raw,snapshot=on \
	-device ide-hd,drive=testdisk,bus=ide.1,serial=CFOS-DMA-TEST
test-task-switch: TEST_SOURCE := tests/task_switch.c
test-scheduler: TEST_SOURCE := tests/scheduler.c
test-vmm: TEST_SOURCE := tests/vmm.c
test-vmm: TEST_LDFLAGS := --wrap=vmm_init
.PHONY: test-interrupt-frame test-wait test-sync test-space test-user test-process
test-process: TEST_SOURCE := tests/process.c
test-process: TEST_QEMU := -rtc base=2026-04-15T13:02:00,clock=vm
test-process: TEST_LDFLAGS := --wrap=keyboard_getchar
test-process: build/process.img
test-process: TEST_DISK := -drive if=none,id=data,file=build/process.img,format=raw,snapshot=on \
	-device ide-hd,drive=data,bus=ide.1
build/process.img: tests/volume.py tests/hello.c tests/greet.h $(USER_ELFS) build/child.elf build/parent.elf \
		build/echo.elf build/libc-test.elf build/proctest.elf tests/note.txt \
		tests/sh_test.sh tests/sh_root.sh tests/sh_root2.sh tests/sh_ls.sh \
		tests/sh_cat.sh tests/sh_echo.sh tests/sh_mkdir.sh tests/sh_rm.sh \
		tests/sh_rmdir.sh | build
	python3 $<

build/system.img: tests/volume.py $(USER_ELFS) Makefile | build
	python3 $< system $(USER_ELFS)

build/libans.a: tests/cc_answer.c | build
	$(CC) $(USER_CFLAGS) -c $< -o build/answer.o
	llvm-ar rcs $@ build/answer.o
build/sources.img: tests/volume.py tests/hello.c tests/greet.h tests/libc.c build/libans.a | build
	python3 $< sources

build/%.elf: tests/%.asm tests/user.ld | build
	$(NASM) $(NASMFLAGS) $< -o build/$*.o
	$(LD_KERNEL) -static -nostdlib -T tests/user.ld -o $@ build/$*.o

test-user: TEST_SOURCE := tests/user.c
test-user: TEST_LDFLAGS := --wrap=interrupt_dispatch
test-space: TEST_SOURCE := tests/space.c
test-space: TEST_LDFLAGS := --wrap=pmm_alloc_page
test-sync: TEST_SOURCE := tests/sync.c
test-sync: TEST_LDFLAGS := --wrap=partition_find_by_name
test-wait: TEST_SOURCE := tests/wait.c
test-interrupt-frame: TEST_SOURCE := tests/interrupt_frame.c
test-interrupt-frame: TEST_LDFLAGS := --wrap=interrupt_dispatch
.PHONY: test-cc test-panic test-shutdown test-reboot test-stress
STRESS_ROUNDS ?= 4096
test-stress: TEST_SOURCE := tests/stress.c
test-stress: TEST_FLAGS := -DSTRESS_ROUNDS=$(STRESS_ROUNDS)
test-stress: TEST_TIMEOUT := 900
TEST_TIMEOUT := 45
test-shutdown test-reboot: TEST_SOURCE := tests/power.c
test-shutdown test-reboot: TEST_LDFLAGS := --wrap=block_flush
test-shutdown test-reboot: TEST_STATUS := 0
test-reboot: TEST_FLAGS := -DTEST_REBOOT=1
TEST_STATUS := 33
test-panic: TEST_SOURCE := tests/panic.c
test-panic: TEST_LDFLAGS := --wrap=console_write_len
test-cc: TEST_SOURCE := tests/cc.c
test-cc: TEST_LDFLAGS := --wrap=console_write_len
test-cc: TEST_TIMEOUT := 100
test-cc test-tcc-math: TEST_BOOT := ide.1
test-cc test-tcc-math: TEST_DISK := -drive if=none,id=data,file=build/sources.img,format=raw,snapshot=on \
	-device ide-hd,drive=data,bus=ide.0 \
	-drive if=none,id=system,file=build/system.img,format=raw,snapshot=on \
	-device ide-hd,drive=system,bus=ide.2
test-cc test-tcc-math: build/sources.img build/system.img
.PHONY: test-boot-local test-usb test-boot-menu
test-boot-menu: bootloader kernel
	$(CC) $(BOOT_CFLAGS) -Werror -c tests/efi_child.c -o build/efi_child.obj
	$(LD_EFI) /subsystem:efi_application /entry:efi_main /nodefaultlib /out:build/efi_child.efi build/efi_child.obj
	python3 tests/boot_menu.py $(OVMF_CODE) $(OVMF_VARS_SRC)

test-usb: build/boot-programs.o
test-usb: TEST_SOURCE := tests/usb_keyboard.c
test-usb: TEST_KERNEL := $(KERNEL_OBJS) build/boot-programs.o
test-usb: TEST_LDFLAGS := --wrap=keyboard_getchar --wrap=process_wait --wrap=console_rotate --wrap=console_clear
test-usb: TEST_QEMU := -machine i8042=off -device qemu-xhci,id=xhci -device usb-kbd,id=kbd,bus=xhci.0
test-usb: TEST_RUNNER := python3 tests/usb_keyboard.py
test-usb: TEST_TIMEOUT := 75
test-boot-local: build/sources.img build/boot-programs.o
test-boot-local: TEST_SOURCE := tests/boot_local.c
test-boot-local: TEST_BOOT := ide.1
test-boot-local: TEST_KERNEL := $(KERNEL_OBJS) build/boot-programs.o
test-boot-local: TEST_LDFLAGS := --wrap=keyboard_getchar --wrap=process_wait --wrap=power_stop --wrap=shell_init
test-boot-local: TEST_DISK := -drive if=none,id=data,file=build/sources.img,format=raw,snapshot=on \
	-device ide-hd,drive=data,bus=ide.0
TEST_BOOT := ide.0
.PHONY: test-ext2 test-ext2-host test-accounts-host
ACCOUNT_OBJS := build/user/accounts-db.o build/user/accounts-files.o build/user/accounts-password.o build/user/accounts-session.o build/user/monocypher.o
ACCOUNT_ELFS := $(addprefix build/accounts/,init.elf login.elf su.elf passwd.elf whoami.elf id.elf useradd.elf userdel.elf)
SYSTEM_ELFS := $(filter-out build/user/init.elf,$(USER_ELFS)) $(ACCOUNT_ELFS)
ACCOUNT_KERNEL := build/kernel-users.o $(filter-out kernel/kernel.o,$(KERNEL_OBJS))
build/accounts/whoami.elf build/accounts/id.elf: build/accounts/identity.elf
	cp $< $@
build/accounts/useradd.elf build/accounts/userdel.elf: build/accounts/manage.elf
	cp $< $@
build/accounts/%.elf: build/user/accounts-%.o $(ACCOUNT_OBJS) build/libc.a build/user/crt0.o user/user.ld | build
	mkdir -p build/accounts
	$(LD_KERNEL) -static -nostdlib --gc-sections -z max-page-size=0x1000 -T user/user.ld \
		-o $@ build/user/crt0.o $< $(ACCOUNT_OBJS) build/libc.a
build/kernel-users.o: kernel/kernel.c kernel/kernel.o Makefile | build
	$(CC) $(KERNEL_CFLAGS) -Werror -DCFOS_USERS -c $< -o $@
users.img: | $(SYSTEM_ELFS)
	python3 scripts/users_image.py new $(SYSTEM_ELFS)
.PHONY: run-users test-accounts accounts-fixture
run-users: users.img bootloader $(ACCOUNT_KERNEL) $(OVMF_VARS_DST)
	mkdir -p build/users-esp/EFI/BOOT build/users-esp/EFI/COREFORGE/KERNELS
	cp image/EFI/BOOT/BOOTX64.EFI build/users-esp/EFI/BOOT/
	$(LD_KERNEL) $(KERNEL_LDFLAGS) -o build/users-esp/EFI/COREFORGE/KERNELS/KERNEL.ELF $(ACCOUNT_KERNEL)
	qemu-system-x86_64 -machine q35,accel=tcg -cpu max -m 2048 -nic none \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=$(OVMF_VARS_DST) \
		-drive if=none,id=esp,file=fat:rw:build/users-esp,format=raw \
		-device ide-hd,drive=esp,bus=ide.0,bootindex=1 \
		-drive if=none,id=system,file=users.img,format=raw -device ide-hd,drive=system,bus=ide.1 $(QEMU_EXTRA)
accounts-fixture: $(SYSTEM_ELFS) build/account_probe.elf
	python3 scripts/users_image.py test $(SYSTEM_ELFS) build/account_probe.elf
test-accounts: accounts-fixture build/kernel-users.o
test-accounts: TEST_SOURCE := tests/accounts_qemu.c
test-accounts: TEST_LDFLAGS := --wrap=keyboard_getchar
test-accounts: TEST_KERNEL := $(ACCOUNT_KERNEL)
test-accounts: TEST_RUNNER := python3 tests/accounts_boot.py
test-accounts: TEST_TIMEOUT := 180
test-accounts: TEST_DISK := -drive if=none,id=system,file=build/accounts-qemu.img,format=raw \
	-device ide-hd,drive=system,bus=ide.1
build/user/monocypher.o: user/vendor/monocypher/monocypher.c user/vendor/monocypher/monocypher.h | build
	$(CC) $(USER_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@
build/user/accounts-%.o: user/accounts/%.c user/accounts/db.h user/accounts/password.h user/accounts/session.h common/cfos_abi.h | build
	$(CC) $(USER_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@
test-accounts-host: $(ACCOUNT_OBJS) | build
	$(CC) -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/accounts.c user/accounts/db.c user/accounts/password.c user/vendor/monocypher/monocypher.c -o build/$@
	build/$@
test-ext2-host: | build
	$(CC) -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/ext2_host.c kernel/vfs.c tests/host_storage.c -pthread -o build/$@
	python3 tests/ext2.py host
test-ext2: TEST_SOURCE := tests/ext2.c
test-ext2: TEST_DISK := -drive if=none,id=data,file=build/ext2-qemu.img,format=raw \
	-device ide-hd,drive=data,bus=ide.1
.PHONY: ext2-fixture
ext2-fixture: build/ext2.img
	cp $< build/ext2-qemu.img
test-ext2: ext2-fixture
test-ext2: TEST_VERIFY := python3 tests/ext2.py verify
build/ext2.img: tests/ext2.py build/ext2_user.elf | build
	python3 $<

TEST_KERNEL := $(KERNEL_OBJS)
.PHONY: test-selfhost selfhost-fixture run-selfhost
run-selfhost: all selfhost-fixture $(OVMF_VARS_DST)
	qemu-system-x86_64 -machine q35,accel=tcg -cpu max -m 1024 -nic none \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=$(OVMF_VARS_DST) \
		-drive if=none,id=esp,file=fat:rw:image,format=raw,snapshot=on \
		-device ide-hd,drive=esp,bus=ide.0,bootindex=1 \
		-drive if=none,id=src,file=build/selfhost.img,format=raw \
		-device ide-hd,drive=src,bus=ide.1
selfhost-fixture: $(KERNEL_OBJS) build/boot-programs.o
	python3 tests/selfhost.py prepare $^
test-selfhost: selfhost-fixture
test-selfhost: TEST_SOURCE := tests/selfhost.c
test-selfhost: TEST_LDFLAGS := --wrap=console_write_len
test-selfhost: TEST_RUNNER := python3 tests/selfhost.py
test-selfhost: TEST_TIMEOUT := 240
test-selfhost: TEST_DISK := -drive if=none,id=data,file=build/selfhost.img,format=raw -device ide-hd,drive=data,bus=ide.1
.PHONY: test-nvme
test-qemu: test-nvme
test-nvme: TEST_SOURCE := tests/nvme.c
test-nvme: TEST_DISK := -drive if=none,id=nvm,file=null-co://,format=raw,snapshot=on \
	-device nvme,drive=nvm,serial=CFOS-NVME
.PHONY: test-net
test-qemu: test-net
build/net.img: tests/volume.py build/workers.elf build/nettest.elf build/user/net.elf build/user/ping.elf build/user/resolve.elf build/user/restrict.elf
	python3 $< net $(filter %.elf,$^)
test-net: build/net.img
test-net: TEST_SOURCE := tests/network.c
test-net: TEST_LDFLAGS := --wrap=console_write_len
test-net: TEST_QEMU := -netdev user,id=lan,restrict=on -device e1000,netdev=lan
test-net: TEST_DISK := -drive if=none,id=data,file=build/net.img,format=raw,snapshot=on -device ide-hd,drive=data,bus=ide.1
test-selfhost test-nvme test-net \
test-usb test-boot-local test-accounts test-ext2 test-stress test-shutdown test-reboot test-panic test-cc test-process test-user test-space test-sync test-wait test-interrupt-frame test-task-switch test-scheduler test-vmm test-ahci64 test-tcc-math: bootloader $(KERNEL_OBJS) | build
	mkdir -p build/$@/EFI/BOOT build/$@/EFI/COREFORGE/KERNELS
	cp image/EFI/BOOT/BOOTX64.EFI build/$@/EFI/BOOT/
	cp $(OVMF_VARS_SRC) build/$@-vars.fd
	$(CC) $(KERNEL_CFLAGS) -O2 -Werror $(TEST_FLAGS) -DTEST_RAM_MIB=$(TEST_RAM_MIB) -c $(TEST_SOURCE) -o build/$@.o
	$(LD_KERNEL) $(KERNEL_LDFLAGS) --wrap=syscall_init $(TEST_LDFLAGS) -o build/$@/EFI/COREFORGE/KERNELS/KERNEL.ELF $(TEST_KERNEL) build/$@.o
	@status=0; timeout $(TEST_TIMEOUT)s $(TEST_RUNNER) qemu-system-x86_64 -machine q35,accel=tcg -cpu max -m $(TEST_RAM_MIB) \
		-display none -serial none -monitor none -nic none -no-reboot $(TEST_QEMU) \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=build/$@-vars.fd \
		-drive file=fat:rw:build/$@,format=raw,if=none,id=esp \
		-device ide-hd,drive=esp,bus=$(TEST_BOOT),bootindex=1 $(TEST_DISK) -debugcon stdio \
		-device isa-debug-exit,iobase=0xf4,iosize=4 || status=$$?; test $$status -eq $(TEST_STATUS)
	$(TEST_VERIFY)

# Boot the current build directly, without TAP, KVM or a prebuilt ESP.
.PHONY: run-local run-demo run-tap run-net
run-net: all build/system.img $(OVMF_VARS_DST)
	qemu-system-x86_64 -machine q35,accel=tcg -cpu max -m 1024 \
		-nic user,model=e1000 \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=$(OVMF_VARS_DST) \
		-drive if=none,id=esp,file=fat:rw:image,format=raw,snapshot=on \
		-device ide-hd,drive=esp,bus=ide.0,bootindex=1 \
		-drive if=none,id=sys,file=build/system.img,format=raw,snapshot=on \
		-device ide-hd,drive=sys,bus=ide.1
run: $(if $(wildcard disk.img),run-local,run-demo)
run-local: DATA_DRIVE = -drive if=none,id=data,file=disk.img,format=raw -device ide-hd,drive=data,bus=ide.0 \
	-drive if=none,id=system,file=build/system.img,format=raw,snapshot=on -device ide-hd,drive=system,bus=ide.2
run-local: BOOT_BUS = ide.1
run-local: disk.img build/system.img
run-demo: DATA_DRIVE = -drive if=none,id=data,file=build/process.img,format=raw,snapshot=on -device ide-hd,drive=data,bus=ide.1
run-demo: BOOT_BUS = ide.0
run-demo: build/process.img
run-local run-demo: all $(OVMF_VARS_DST)
	qemu-system-x86_64 -machine q35,accel=tcg -cpu max -m 2048 -nic none \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=$(OVMF_VARS_DST) \
		-drive if=none,id=esp,file=fat:rw:image,format=raw \
		-device ide-hd,drive=esp,bus=$(BOOT_BUS),bootindex=1 $(DATA_DRIVE) $(QEMU_EXTRA)

tap-up:
	@sudo scripts/tap-setup.sh

disk:
	@./scripts/mkdisk.sh

disk-rebuild: disk-clean disk

disk-clean:
	@rm -f disk.img && echo "[disk-clean] disk.img removed"

run-tap: all $(OVMF_VARS_DST) tap-up disk build/system.img
	qemu-system-x86_64 \
		-machine q35 \
		-m 8192M \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=$(OVMF_VARS_DST) \
		-drive id=disk0,if=none,file=disk.img,format=raw \
		-device ich9-ahci,id=ahci \
		-device ide-hd,drive=disk0,bus=ahci.0 \
		-drive id=esp,if=none,file=esp.img,format=raw \
		-device ide-hd,drive=esp,bus=ahci.1,bootindex=1 \
		-netdev tap,id=net0,ifname=tap0,script=no,downscript=no \
		-device e1000e,netdev=net0,mac=52:54:00:12:34:56 \
		-object filter-dump,id=fd0,netdev=net0,file=qemu-net.pcap \
		-no-reboot -no-shutdown \
		-d int,cpu_reset,guest_errors \
		-serial stdio \
		-drive id=rootfs,if=none,file=root.img,format=raw \
		-device ide-hd,drive=rootfs,bus=ahci.2 \
		-drive id=system,if=none,file=build/system.img,format=raw,snapshot=on \
		-device ide-hd,drive=system,bus=ahci.3 \
		-enable-kvm \
		-cpu host \
		-smp 8 \
		-D qemu.log

rebuild: clean all

clean:
		rm -rf build qemu.log qemu-net.pcap image/EFI/BOOT/BOOTX64.EFI image/EFI/COREFORGE/KERNELS/KERNEL.ELF kernel/*.o
