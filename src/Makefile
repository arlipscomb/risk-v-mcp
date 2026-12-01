# Starter Makefile: freestanding RV64 kernel, built and run under QEMU (virt machine)
#
# Layout expected:
#   src/*.c, src/*.S   kernel sources (entry stub, trap code, C)
#   linker.ld          linker script placing the image at 0x80200000
#
# Targets:
#   make            build build/kernel.elf
#   make run        boot it in QEMU (exit with Ctrl-A then X)
#   make debug      boot it in QEMU halted, waiting for GDB on port 1234
#   make gdb        attach the cross GDB to a running "make debug"
#   make dump       disassemble the kernel
#   make hosttest   build and run tools/hosttest_codefile.c on the host (needs
#                   a native gcc; checks the code file reader and writer,
#                   and the loader against stubbed memory)
#   make rvfs       build build/rvfs, a host tool that formats a disk image and
#                   copies files, including code files, in and out of it
#   make rvcfwrap   build build/rvcfwrap, which turns a linked ELF file into a
#                   code file (see tools/user.ld, examples/)
#   make examples   build the example programs into build/examples/*.rvcf
#   make install-demo  put the examples on disk.img (formatting it if needed);
#                   BIN/INIT is run after the boot self-tests
#   make clean      remove build output
#   make distclean  also remove disk.img

# Arch Linux uses riscv64-elf-; other distros often use riscv64-unknown-elf-
CROSS   ?= riscv64-elf-
CC      := $(CROSS)gcc
OBJDUMP := $(CROSS)objdump
GDB     := $(CROSS)gdb
HOSTCC  ?= gcc
QEMU    ?= qemu-system-riscv64

BUILD := build
TARGET := $(BUILD)/kernel.elf

# Raw disk image attached to QEMU as a virtio-blk device. It is created once
# and then left alone, so what the kernel writes to it persists across runs.
DISK := disk.img

SRC_C := $(wildcard src/*.c)
SRC_S := $(wildcard src/*.S)
OBJS  := $(patsubst src/%.c,$(BUILD)/%.o,$(SRC_C)) \
         $(patsubst src/%.S,$(BUILD)/%.o,$(SRC_S))
DEPS  := $(OBJS:.o=.d)

# zicsr and zifencei must be named explicitly with current binutils
ARCHFLAGS := -march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany -mno-relax

CFLAGS := $(ARCHFLAGS) -std=c11 -O2 -g \
          -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
          -Wall -Wextra -Werror \
          -Isrc -MMD -MP
ASFLAGS := $(ARCHFLAGS) -ffreestanding -g -MMD -MP
LDFLAGS := -nostdlib -static -no-pie -T linker.ld -z max-page-size=4096

# force-legacy=false makes QEMU's virtio-mmio devices speak the modern
# (version 2) protocol that the driver expects.
QEMUFLAGS := -machine virt -m 128M -smp 1 -nographic -bios default \
             -kernel $(TARGET) \
             -global virtio-mmio.force-legacy=false \
             -drive file=$(DISK),if=none,format=raw,id=hd0 \
             -device virtio-blk-device,drive=hd0

.PHONY: all run debug gdb dump hosttest rvfs rvcfwrap examples install-demo clean distclean

all: $(TARGET)

$(TARGET): $(OBJS) linker.ld | $(BUILD)
	$(CC) $(ARCHFLAGS) $(LDFLAGS) -o $@ $(OBJS)

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/%.o: src/%.S | $(BUILD)
	$(CC) $(ASFLAGS) -c -o $@ $<

$(BUILD):
	mkdir -p $@

$(DISK):
	dd if=/dev/zero of=$@ bs=1M count=4 status=none
	printf 'Hello from the disk image!\n' | dd of=$@ conv=notrunc status=none

run: $(TARGET) $(DISK)
	$(QEMU) $(QEMUFLAGS)

# -s opens a GDB server on :1234, -S halts the CPU until GDB connects
debug: $(TARGET) $(DISK)
	$(QEMU) $(QEMUFLAGS) -s -S

gdb: $(TARGET)
	$(GDB) $(TARGET) -ex "target remote :1234"

dump: $(TARGET)
	$(OBJDUMP) -d -S $(TARGET) | less

# The code file reader and writer need only the C headers, so they also build
# natively, with the sanitizers on, to be tested without booting anything.
hosttest: | $(BUILD)
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest tools/hosttest_codefile.c \
	    src/codefile.c src/codefile_build.c
	$(BUILD)/hosttest
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_loader tools/hosttest_loader.c \
	    src/loadimg.c src/load.c src/bind.c src/codefile.c src/codefile_build.c
	$(BUILD)/hosttest_loader
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_jobtab tools/hosttest_jobtab.c src/jobtab.c
	$(BUILD)/hosttest_jobtab
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_syscall tools/hosttest_syscall.c src/syscall.c \
	    src/sysfile.c src/uaccess.c src/load.c src/fs.c src/kprintf.c \
	    src/codefile.c src/codefile_build.c
	$(BUILD)/hosttest_syscall
	$(MAKE) --no-print-directory rvfs
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror -Isrc \
	    -o $(BUILD)/mkrvcf_test tools/mkrvcf_test.c src/codefile.c src/codefile_build.c
	sh tools/test_rvfs.sh $(BUILD)/rvfs $(BUILD)/mkrvcf_test
	$(MAKE) --no-print-directory rvcfwrap
	CROSS=$(CROSS) sh tools/test_rvcfwrap.sh $(BUILD)/rvcfwrap $(BUILD)/rvfs

rvfs: | $(BUILD)
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror -Isrc -o $(BUILD)/rvfs \
	    tools/rvfs.c src/fs.c src/codefile.c

rvcfwrap: | $(BUILD)
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror -Isrc -o $(BUILD)/rvcfwrap \
	    tools/rvcfwrap.c src/codefile.c src/codefile_build.c

examples: rvcfwrap
	CROSS=$(CROSS) sh tools/build_examples.sh $(BUILD)/examples $(BUILD)/rvcfwrap

# Puts the examples on the disk image. LIB/SHOUT is the library; BIN/INIT is
# the program the kernel runs after its self-tests (here, the one that calls
# the library). Stop QEMU first: do not change the image while it is running.
install-demo: examples rvfs $(DISK)
	$(BUILD)/rvfs $(DISK) ls >/dev/null 2>&1 || $(BUILD)/rvfs $(DISK) format
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/examples/shout.rvcf LIB/SHOUT
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/examples/hello.rvcf DEMO/HELLO
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/examples/useshout.rvcf DEMO/USESHOUT
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/examples/useshout.rvcf BIN/INIT
	$(BUILD)/rvfs $(DISK) ls

clean:
	rm -rf $(BUILD)

distclean: clean
	rm -f $(DISK)

-include $(DEPS)
