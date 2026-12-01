# SMP plan

Goal: run jobs on several harts at once under QEMU `virt -smp N`, without
changing the job model (private address spaces, no shared memory, syscalls,
events). This is a plan only; no code has been written.

## Status

- Step 1 (cpu structure, big lock, device-tree cpu list): done, boots on QEMU.
- Step 2 (starting the other harts): done, boots on QEMU with `SMP=4`.
- Step 3 (scheduler on every hart, wake-up interrupts): written; adds the system
  calls CPUID (24) and TICKS (25) and the demos BIN/SPIN and BIN/PAR. The boot-time
  self-tests still run on the boot hart alone (the others are released just before
  the first real job, `smp_release`).
- Step 4 (a panic on any hart stops them all; the clock): written. The clock is now
  derived from the time counter, not counted in the boot hart's timer interrupt.
  `make run PANIC_TEST=<cpu>` builds a kernel in which that cpu panics on purpose.
- Step 5 (assertions that the lock is held, stress demos): delivered and tested on QEMU with 4 harts (CHURN: 400 jobs, 0 problems; PING: 2000 round trips, 0 missed). Step 4 panic stop tested with PANIC_TEST=2: one PANIC line, the other harts stopped. `LOCK_CHECK()` (src/lockcheck.h) at the top of the functions in pmm, event, jobtab, fs, sysfile, syscall, irq and job that need the lock; trap_handler checks the lock is held on leaving and not held on return to user mode. Demos: CHURN (job create/exit storm), PING (event ping-pong between two jobs). The job exit line shows the cpu when several harts are online.

## 1. Where we start

What the current kernel does, as it affects SMP:

- `entry.S` runs one hart on one boot stack (`__stack_top`) and clears BSS.
  `kmain(hartid, dtb)` does everything. Other harts are never started. The
  Makefile passes `-smp 1`.
- `sched_run()` is a loop on the boot hart with one global `sched_ctx` and one
  global `current`. A job runs on its own 4 KiB kernel stack and returns to the
  loop through `kctx_switch`.
- The kernel is not preemptible. Syscalls and traps run with `sstatus.SIE`
  clear. The only place S-mode takes an interrupt is the `wfi` in `irq_idle`.
- Every kernel data structure is a plain global with no locking:
  `job_table`, `event table`, pmm free list, UART TX ring, console RX ring,
  `io_buf`, the fs buffers (`meta_buf`, `data_buf`, ...), the virtio-blk
  queue (polled).
- Timer: Sstc `stimecmp`, `timer_ticks()` counts ticks at TIMER_HZ = 100.
- Device interrupts: one PLIC S-mode context (the boot hart's), from the DTB.

The last two points of the first list make the first design easy: all kernel
code already runs with interrupts off, so a lock is enough to make it safe.

## 2. Design decisions

### 2.1 One big kernel lock first (recommended)

Take one lock when a hart enters the kernel and drop it when it returns to
user mode. User code (the compiled Oberon programs) runs in parallel on all
harts; kernel code runs one hart at a time.

Why this and not fine-grained locks:

- All shared state listed above is touched only inside the kernel, so one lock
  covers all of it, including the fs buffers and the polled disk. No data
  structure needs to be audited one by one.
- Kernel entry points are few: trap entry, the secondary-hart start, and the
  scheduler loop. Any lock placement mistake shows up as an immediate hang or
  assertion, not a rare race.
- It costs throughput only for syscall-heavy work. Compute-bound jobs scale.
  The workload this OS targets is mostly compute plus occasional I/O.
- It can be refined later, one subsystem at a time (section 7), without
  changing the model.

Rule that makes it work: **the lock is held exactly when the hart is in the
kernel with SIE clear.** Interrupts are enabled only in user mode and in the
idle wait, and the idle wait runs with the lock released. So an interrupt
handler never finds its own hart already holding the lock (that would be a
self-deadlock).

### 2.2 Lock type

Ticket lock (`amoadd` ticket, spin on `now_serving`), `fence rw,rw` around
acquire and release. Fair, so no hart starves. Needs the A extension, which
QEMU's default `rv64` CPU has.

Debug aids from the start:

- owner hart stored in the lock; `lock_assert_held()` in the functions that
  now require the lock (`job_*`, `event_*`, `pmm_*`, `uart_*`, `fs_*`).
- spin counter: after a very large count, print the owner and panic.

### 2.3 Hart numbering

Boot hart is whatever OpenSBI chose; hart IDs from the DTB `cpu@N` nodes need
not be 0..N-1. Keep a table `hart_id[ncpu]`, give each hart a logical index,
and keep a pointer to its `struct cpu` in `tp`.

`struct cpu` (per hart): logical index, hart id, `current` job, `sched_ctx`,
idle flag, slice tick counter, boot stack top.

Rule: never keep a `struct cpu *` in a local variable across a `kctx_switch`.
A job that was switched out can resume on another hart. Re-read `tp` after
every switch (use `cpu()` as an inline function, not a cached pointer).

### 2.4 Scheduler

- Each hart runs `sched_run()` with its own `sched_ctx` and its own `current`
  (both in `struct cpu`).
- `pick_next()` runs under the lock and claims the job: state RUNNING plus a
  `job->hart` field. A job is on exactly one hart at a time, so its address
  space and kernel stack have one user.
- A job may resume on a different hart each time. That is fine: its trap frame
  and kernel context live on its own kernel stack, and the lock
  acquire/release gives the memory ordering.
- When a job traps, the C trap handler takes the lock first thing; the
  assembly stub only saves registers on the job's own kernel stack, which is
  private. `trap_return` releases the lock just before `sret`. A newly started
  job is entered through the same path, so the scheduler's lock hold is handed
  to it and released there.
- Before every return to user mode run `fence.i`. Code pages are written by
  whichever hart loaded the job; another hart may run it later and its
  instruction cache is not coherent with those stores.
- `vm_activate` already does `sfence.vma` around `satp`; that is local to the
  hart and is enough for per-job spaces (no ASIDs).

### 2.5 Idle harts and wake-up

- A hart with nothing to run releases the lock, enables `SSIE` (software
  interrupt) plus the timer, and executes `wfi` (re-check pending first, as
  `irq_idle` does now).
- Anything that makes a job runnable (event cause, console input, timeout,
  child exit, job create) calls `cpu_kick_idle()`: if some hart is idle, send
  it an IPI with SBI `sbi_send_ipi` (IPI extension `0x735049`, hart mask).
  The handler clears `sip.SSIP` and returns to the loop.
- Idle timer wake-ups stay as they are: each hart takes its own timer tick
  anyway.

### 2.6 Time

- Each hart arms its own `stimecmp` and uses its own tick count for the time
  slice.
- Global `timer_ticks()` advances only on the boot hart's tick (so waits and
  `jobtab_wake_expired` see one clock). Any hart can call
  `jobtab_wake_expired`; it is idempotent and runs under the lock.
- Because the boot hart's tick is what advances time, the boot hart must not
  be allowed to stay in a long user run without ticks: its timer interrupt
  already ends the slice, so this holds.

### 2.7 Devices and interrupts

- Route the UART (and virtio-blk, if later interrupt-driven) PLIC source to
  one hart only: enable it in the boot hart's context, leave the other harts'
  contexts disabled. The ISR takes the lock like any trap.
- Other harts' PLIC contexts come from `interrupts-extended` in the DTB
  (already parsed for the boot hart in `dt.c`); extend it to a per-hart table.
- Console output from any hart goes through the same UART ring under the lock.
  `kprintf` stays polled under the lock.

### 2.8 Deadlock rule and `run_init`

`stop_deadlocked` currently fires when nothing is runnable and nothing
waits for console or timeout. With several harts it must also require that
**no job is RUNNING on any hart**, otherwise a job in user mode could still
cause the event someone waits for. Keep a `running_count`.

When no job exists at all, `sched_run` returns on today's boot hart. With SMP:
only the boot hart runs `run_init`; secondary harts stay in the idle loop
and pick up whatever jobs exist. The restart logic stays on the boot hart.

### 2.9 Panic

A panic on one hart sets a global `panicking` flag, prints, and sends an IPI
to all other harts; spinners and idle harts check the flag and park (`wfi`
loop with SIE clear). Otherwise the other harts would keep running jobs and
may print over the report.

### 2.10 TLB shootdown

Not needed now. Kernel mappings are fixed after boot and each user space is
used by one hart at a time. It becomes necessary if one hart can change or
free a space that another hart is running, i.e. when "kill another job" is
added (Ctrl-C from the keyboard): it will mark the job, send an IPI to its
hart, and the target hart will stop it at the next trap or IPI. Plan the IPI
handler with a small per-hart request word (`CPU_REQ_STOP`, `CPU_REQ_PANIC`,
`CPU_REQ_FENCE`) so that comes without redesign.

## 3. Secondary hart bring-up

1. Read the cpu list from the DTB (`dt.c`): hart ids, PLIC contexts. Cap at
   `MAX_HARTS` (8).
2. Allocate per-hart boot stacks (static `.bss` array, 16 KiB each) and a
   `struct cpu` each.
3. For each other hart call SBI HSM `hart_start(hartid, secondary_entry,
   &cpu)` (extension `0x48534D`, function 0). It returns when the hart is
   *started*, not when it is online, so wait for an `online` flag with a
   timeout and report harts that never arrive.
4. `secondary_entry` (assembly): `a0` = hart id, `a1` = `struct cpu *`.
   Set `tp`, `sp` from it, `sscratch` = 0, `stvec` = trap vector, `satp` =
   kernel root (the boot hart built it), `sfence.vma`, then call
   `secondary_main`.
5. `secondary_main`: take the lock, set up the local timer, mark online,
   print `hart N online`, go to `sched_run`.

Harts must not run the BSS clear again: only the boot hart's `_start` does it.
A secondary hart that starts through `_start` by accident would wipe the
kernel's state, so it needs its own entry symbol.

## 4. Steps

Each step builds, passes `make hosttest`, and boots with `-smp 1` exactly as
before; SMP shows up only from step 3.

| Step | Content | Test |
|------|---------|------|
| 1 | `struct cpu` + `tp`; move `current` and `sched_ctx` into it; `lock.c/h` (ticket lock + asserts); take/release the big lock in trap entry/return, `kmain` and the idle path; DTB cpu list; Makefile `SMP ?= 1` | host: lock under threads (TSan), cpu table from DTB; QEMU `-smp 1` still boots |
| 2 | Secondary start: HSM `hart_start`, entry stub, `secondary_main` prints "hart N online" and idles | QEMU `-smp 4`: four "online" lines; shell works on hart 0 |
| 3 | Scheduler on all harts: claim in `pick_next`, `job->hart`, `fence.i`, IPI kick (`cpu_kick_idle`), `running_count` for deadlock rule | host: N threads as harts over the real scheduler logic with fake context switch; QEMU: parallel compute jobs |
| 4 | Per-hart timer and slice, global tick from boot hart; panic stops all harts | host: tick/slice logic; QEMU: forced panic with `-smp 4` |
| 5 | Hardening: lock-held assertions in each subsystem, spin timeout report, stress demos (`BIN/SPIN` compute jobs, event ping-pong across harts, many spawns/exits), show hart in the job-exit line | QEMU `-smp 1/2/4/8` |

## 5. What I can test here and what I cannot

There is still no QEMU in my sandbox, so, as with the console and events, the
host tests cover the logic and the first real run is yours. Ordering matters
more than before: SMP failures are timing dependent.

Host (ASan/UBSan, and TSan where threads are used):

- ticket lock: mutual exclusion, fairness order, with real pthreads;
- scheduler claim/release with N threads standing in for harts, a fake
  `kctx_switch`, and a job table checker (a job is never on two harts; every
  runnable job eventually runs; no lost wake-ups);
- deadlock rule with `running_count` (no false positives while a job runs);
- idle/kick protocol: a kick sent between "check" and `wfi` is not lost
  (modelled with the same pending-then-sleep order as `irq_idle`);
- DTB cpu and PLIC context tables on generated trees (extends `hosttest_dt`);
- mutation checks as before (remove a lock, drop a `fence.i` call, remove a
  kick) and make sure the tests fail.

Only QEMU can show: real memory ordering, `fence.i` effects, HSM behaviour
with your OpenSBI version, and IPI delivery. Run with
`-smp 4 -accel tcg,thread=multi` (the default on most hosts) and also with
`thread=single` to separate real races from timing luck.

## 6. Risks

- **Lock held across a block or wait.** Any `wfi`, polled-disk wait, or
  console wait with the lock held stops all harts. The polled virtio-blk
  request holds the lock for the whole disk access. Acceptable at first;
  the fix is the interrupt-driven disk in section 7.
- **Stale `cpu` pointer after a switch** (section 2.3). Mitigation: `cpu()`
  is a macro reading `tp`; code review plus a debug check that
  `cpu()->current == job` after resume.
- **Lost wake-up between the idle check and `wfi`.** Mitigation: same
  pattern as today's `irq_idle` (interrupts masked while checking; pending
  bits wake `wfi` even with SIE clear).
- **IPI to a hart that is mid-start.** `cpu_kick_idle` only targets harts
  marked online and idle.
- **QEMU and OpenSBI versions.** Older OpenSBI uses a boot-hart lottery and
  leaves others spinning; newer ones hold them stopped for HSM. `hart_start`
  works for both; the entry code makes no assumption about the boot hart id.
- **Time spent.** Step 3 is the one that can hang in ways a host test does
  not see. I will keep steps small and add a boot-time self-check for lock
  state at each user-mode return (cheap, removable).

## 7. After SMP (not part of this plan)

- Split the big lock: pmm, then events/jobtab, then the console, then fs.
- Interrupt-driven virtio-blk with sleeping jobs, so disk I/O does not hold
  the lock.
- Kill a job from the keyboard (needs the IPI request word from 2.10).
- Optional job-to-hart affinity and a per-hart run queue.
- Per-hart PLIC routing of device interrupts.

## 8. Decisions I need from you

1. **Big lock first**: ok? (recommended; fine-grained locking only later)
2. **Maximum harts**: 8 (static stacks 8 x 16 KiB)? QEMU default test
   setting `SMP ?= 4`?
3. **Panic on any hart stops everything** (section 2.9): ok?
