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
#   make install-shell  as install-demo, and make the shell BIN/INIT: after the
#                   boot tests you get a prompt (Ctrl-D or exit leaves it)
#   make clean      remove build output
#   make distclean  also remove disk.img

# Arch Linux uses riscv64-elf-; other distros often use riscv64-unknown-elf-
CROSS   ?= riscv64-elf-
CC      := $(CROSS)gcc
OBJDUMP := $(CROSS)objdump
GDB     := $(CROSS)gdb
HOSTCC  ?= gcc
QEMU    ?= qemu-system-riscv64
SMP     ?= 1   # harts for QEMU: make run SMP=4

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
# make run PANIC_TEST=2 builds a kernel in which cpu 2 panics on purpose after a
# second of running jobs (PANIC_TEST_AFTER ticks, default 100), to try stopping
# all harts. Do `make clean` when switching it on or off.
ifdef PANIC_TEST
CFLAGS += -DPANIC_TEST_CPU=$(PANIC_TEST) -DPANIC_TEST_AFTER=$(or $(PANIC_TEST_AFTER),100)
endif
ASFLAGS := $(ARCHFLAGS) -ffreestanding -g -MMD -MP
LDFLAGS := -nostdlib -static -no-pie -T linker.ld -z max-page-size=4096

# force-legacy=false makes QEMU's virtio-mmio devices speak the modern
# (version 2) protocol that the driver expects.
QEMUFLAGS := -machine virt -m 128M -smp $(SMP) -nographic -bios default \
             -kernel $(TARGET) \
             -global virtio-mmio.force-legacy=false \
             -drive file=$(DISK),if=none,format=raw,id=hd0 \
             -device virtio-blk-device,drive=hd0

.PHONY: all run debug gdb dump hosttest obc oberon-test olib install-olib rvfs rvcfwrap examples shell install-demo install-shell clean distclean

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
# The Oberon compiler is a host program (not part of the kernel build).
OBSRC := oberon/obscan.c oberon/obparse.c oberon/obcheck.c oberon/obdump.c oberon/obgen.c \
    oberon/obsym.c oberon/obrvcf.c oberon/obkernel.c src/codefile.c src/codefile_build.c

obc: | $(BUILD)
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror -Ioberon -Isrc \
	    -o $(BUILD)/obc oberon/obc.c $(OBSRC) oberon/rvsim.c -lm

oberon-test: | $(BUILD)
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Ioberon -Isrc \
	    -o $(BUILD)/test_parse oberon/test_parse.c $(OBSRC) -lm
	$(BUILD)/test_parse
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Ioberon -Isrc \
	    -o $(BUILD)/test_check oberon/test_check.c $(OBSRC) -lm
	$(BUILD)/test_check
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Ioberon -Isrc \
	    -o $(BUILD)/test_rvsim oberon/test_rvsim.c oberon/rvsim.c -lm
	$(BUILD)/test_rvsim
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Ioberon -Isrc \
	    -o $(BUILD)/test_rvsim_fp oberon/test_rvsim_fp.c oberon/rvsim.c -lm
	$(BUILD)/test_rvsim_fp
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Ioberon -Isrc \
	    -o $(BUILD)/test_gen oberon/test_gen.c $(OBSRC) oberon/rvsim.c -lm
	$(BUILD)/test_gen
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Ioberon -Isrc \
	    -o $(BUILD)/test_mod oberon/test_mod.c $(OBSRC) oberon/rvsim.c -lm
	$(BUILD)/test_mod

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
	    -o $(BUILD)/hosttest_event tools/hosttest_event.c src/event.c src/jobtab.c
	$(BUILD)/hosttest_event
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_syscall tools/hosttest_syscall.c src/syscall.c \
	    src/sysfile.c src/uaccess.c src/conin.c src/lined.c src/event.c src/load.c src/fs.c src/kprintf.c \
	    src/codefile.c src/codefile_build.c
	$(BUILD)/hosttest_syscall
	$(CC) -march=rv64im_zicsr_zifencei -mabi=lp64 -mno-relax -ffreestanding -Isrc -c -o $(BUILD)/user_blobs_nc.o src/user_blobs.S
	CROSS=$(CROSS) sh tools/extract_blob.sh $(BUILD)/user_blobs_nc.o user_array_start user_array_end $(BUILD)/user_array.bin
	$(HOSTCC) -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc -Ioberon \
	    -o $(BUILD)/hosttest_array tools/hosttest_array.c src/array.c oberon/rvsim.c -lm
	$(BUILD)/hosttest_array $(BUILD)/user_array.bin
	$(HOSTCC) -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_lock tools/hosttest_lock.c src/lock.c -lpthread
	$(BUILD)/hosttest_lock
	$(HOSTCC) -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=thread -Isrc \
	    -o $(BUILD)/hosttest_lock_tsan tools/hosttest_lock.c src/lock.c -lpthread
	$(BUILD)/hosttest_lock_tsan
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_cpumap tools/hosttest_cpumap.c src/cpumap.c
	$(BUILD)/hosttest_cpumap
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_fpdecode tools/hosttest_fpdecode.c src/fpdecode.c
	$(BUILD)/hosttest_fpdecode
	$(HOSTCC) -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_sched tools/hosttest_sched.c src/sched.c src/lock.c -lpthread
	$(BUILD)/hosttest_sched
	$(HOSTCC) -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=thread -Isrc \
	    -o $(BUILD)/hosttest_sched_tsan tools/hosttest_sched.c src/sched.c src/lock.c -lpthread
	$(BUILD)/hosttest_sched_tsan
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_conin tools/hosttest_conin.c src/conin.c src/lined.c
	$(BUILD)/hosttest_conin
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_lined tools/hosttest_lined.c src/lined.c
	$(BUILD)/hosttest_lined
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_irq tools/hosttest_irq.c src/irq.c src/rxring.c src/jobtab.c
	$(BUILD)/hosttest_irq
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -DHOST_TEST -Isrc \
	    -o $(BUILD)/hosttest_uart tools/hosttest_uart.c src/uart.c src/rxring.c
	$(BUILD)/hosttest_uart
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc \
	    -o $(BUILD)/hosttest_dt tools/hosttest_dt.c src/dt.c src/fdt.c
	$(BUILD)/hosttest_dt
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc -Iuser \
	    -DHOST_TEST -Dmain=sh_main -c -o $(BUILD)/sh_host.o user/sh.c
	$(HOSTCC) -std=c11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined -Isrc -Iuser \
	    -DHOST_TEST -o $(BUILD)/hosttest_shell tools/hosttest_shell.c \
	    $(BUILD)/sh_host.o user/ulib.c user/shline.c
	$(BUILD)/hosttest_shell
	$(MAKE) --no-print-directory oberon-test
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
# The Oberon library (Kernel, Strings, Out, In, Files) and the example program, as code files
olib: obc
	sh tools/build_olib.sh $(BUILD)/obc $(BUILD)/olib oberon/examples/Hello.mod oberon/examples/Events.mod oberon/examples/EvChild.mod oberon/examples/EvDead.mod oberon/examples/Spin.mod oberon/examples/Par.mod oberon/examples/Nop.mod oberon/examples/Churn.mod oberon/examples/Ping.mod oberon/examples/Pong.mod oberon/examples/Mandel.mod oberon/examples/Numeric.mod oberon/examples/FpSpin.mod oberon/examples/FpPar.mod

# ... stored on the disk image: the libraries under their module names, programs as BIN/NAME
install-olib: olib rvfs $(DISK)
	$(BUILD)/rvfs $(DISK) ls >/dev/null 2>&1 || $(BUILD)/rvfs $(DISK) format
	RVFS=$(BUILD)/rvfs IMAGE=$(DISK) sh tools/build_olib.sh $(BUILD)/obc $(BUILD)/olib oberon/examples/Hello.mod oberon/examples/Events.mod oberon/examples/EvChild.mod oberon/examples/EvDead.mod oberon/examples/Spin.mod oberon/examples/Par.mod oberon/examples/Nop.mod oberon/examples/Churn.mod oberon/examples/Ping.mod oberon/examples/Pong.mod oberon/examples/Mandel.mod oberon/examples/Numeric.mod oberon/examples/FpSpin.mod oberon/examples/FpPar.mod
	$(BUILD)/rvfs $(DISK) ls

install-demo: examples rvfs $(DISK)
	$(BUILD)/rvfs $(DISK) ls >/dev/null 2>&1 || $(BUILD)/rvfs $(DISK) format
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/examples/shout.rvcf LIB/SHOUT
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/examples/hello.rvcf DEMO/HELLO
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/examples/useshout.rvcf DEMO/USESHOUT
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/examples/useshout.rvcf BIN/INIT
	$(BUILD)/rvfs $(DISK) ls

# The shell (user/sh.c), as a code file in build/user/sh.rvcf.
shell: rvcfwrap
	CROSS=$(CROSS) sh tools/build_user.sh $(BUILD)/user $(BUILD)/rvcfwrap

# The demos plus the shell: BIN/SH is the shell and BIN/INIT is another copy of
# it, so the kernel starts it after its self-tests. Type help at the prompt.
# (make install-demo puts the old BIN/INIT back.) Stop QEMU first.
install-shell: install-demo shell
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/user/sh.rvcf BIN/SH
	$(BUILD)/rvfs $(DISK) put --stamp $(BUILD)/user/sh.rvcf BIN/INIT
	$(BUILD)/rvfs $(DISK) ls

clean:
	rm -rf $(BUILD)

distclean: clean
	rm -f $(DISK)

-include $(DEPS)
