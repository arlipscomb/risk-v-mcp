# Plan: REAL (floating point) for Oberon and the kernel

Status: decisions 1-3 below accepted (64-bit REAL, IEEE results without traps, REAL passed in
integer registers). **All six steps are done and tested** (host tests with ASan/UBSan; on QEMU with 4 harts:
the boot test ten boots in a row, `BIN/NUMERIC` (82 checks OK), `BIN/MANDEL` (checksum 63264) and `BIN/FPPAR`
(four jobs, jobs moved between harts, no FP errors).
Facts below were checked in the source, except where marked "to check".

## 1. Where things stand

- The virtual harts (QEMU `virt`, default RV64 CPU, no `-cpu` option in the Makefile) should
  have F and D. To check: OpenSBI prints the ISA string at boot (look for `fd` in it).
- Kernel and user code are built `-march=rv64imac_zicsr_zifencei`: no FP instruction is
  ever generated.
- The kernel never touches `sstatus.FS`, saves no FP registers and no `fcsr`.
  `job.c` builds a job's first `sstatus` as `csr_read(sstatus)` with SPP/SIE cleared and
  SPIE set, so whatever FS value the boot hart has would be copied into every job. That
  must change before any job executes an FP instruction.
- Oberon: the scanner reads real literals; the checker has `TY_REAL` (size 8, align 8) and
  rejects every use with "REAL is not supported yet" (obcheck.c: types, literals, `/`,
  `FLOOR FLT PACK UNPK`).
- The host-side test machine `oberon/rvsim.c` executes only the integer subset.

## 2. Decisions to make first

1. **Width of REAL.** The Oberon-07 report says 32 bit; the checker already gives REAL
   size 8. Recommendation: 64-bit IEEE double, no LONGREAL, and say so in DESIGN.md as a
   deliberate deviation. It matches the hardware's D instructions and avoids
   single-precision surprises.
2. **FP errors.** RISC-V never traps on FP: divide by zero, overflow and invalid give
   inf/NaN and set flags. The report leaves them undefined. Recommendation: follow IEEE
   (inf/NaN, no trap), except where a REAL becomes an INTEGER (`FLOOR`) and the result does
   not fit: that is a range trap, as `CHR` and `BYTE` already are.
3. **Calling convention.** Recommendation: REAL values live in FP registers inside
   expressions, but are passed and returned in the *integer* registers as their 64 bits
   (`fmv.x.d` / `fmv.d.x`), like the soft-float lp64 convention. Then the argument
   numbering, the Kernel library, the loader's signature hashes and the DESIGN.md rules
   stay unchanged. The cost is two cheap moves per call.

## 3. Steps

Each step ends delivered and tested like the others (host tests with ASan/UBSan first;
QEMU check by you).

### Step 1: kernel support for FP state (delivered)
As built: lazy enable only (FS = Off at job start; the illegal-instruction trap for an FP
opcode, recognised from stval by src/fpdecode.c, switches the unit on with zeroed registers
and retries). Save at fp_leave only if FS = Dirty, load at fp_dispatch for FP-using jobs,
both in the scheduler loop of job.c. Relies on the hart putting the instruction in stval
for an illegal-instruction trap (QEMU does); if a hart left 0 there, an FP job would be
killed with the usual trap message, never run with wrong state. The boot self-test runs
on one hart (secondaries are parked then); the migration case is covered later by the
Mandel demo on 4 harts.
- Give each job a saved FP area (32 x 8 bytes + `fcsr`, 264 bytes) and a flag "has FP
  state". A job that never uses FP costs nothing.
- Job start: `tf->sstatus` gets FS = Off (so a stray FP instruction is an illegal
  instruction, killing the job). Enabling is lazy: the illegal-instruction trap for an FP
  opcode with FS = Off sets FS = Initial (registers zero), marks the job as FP-using and
  retries. (Alternative: set FS = Initial for every job; simpler, slightly more state.
  Decide when writing.)
- Leaving a hart (every switch out, including migration): if FS = Dirty, save the FP area
  and set FS = Clean. At dispatch of an FP-using job: load the area, FS = Clean.
  The kernel never uses FP itself, so traps within the same job need no FP handling.
- With SMP a job may migrate, so state is always saved when the job leaves a hart: no
  lazy per-hart FPU ownership.
- Build: the kernel stays `rv64imac`. The loader/job code needs the `fsd/fld` loops, so
  `fpu.S` is assembled with `-march=rv64imafd` only for that file.
- Boot self-test: a user blob that fills the FP registers with a job-specific pattern,
  yields, and checks them again; two copies with different patterns run at once, on
  different harts with SMP. Plus one that executes an FP op without FP being usable
  and must be killed, not the kernel.

### Step 2: FP in the host simulator
As built: `oberon/rvsim.c` has the D subset listed below plus FMADD/FMSUB/FNMSUB/FNMADD, FCLASS,
falling back on the host's `double` arithmetic with the host rounding mode set per instruction
(it needs `-lm`; the Makefile has it). Every NaN result is the canonical NaN, fflags are
collected from the host's exception flags, fcsr/frm/fflags work as CSRs, and single
precision is illegal. Tests: `oberon/test_rvsim_fp.c` runs code assembled from
`test_rvsim_fp.S` (regenerate its header with `sh oberon/gen_rvsim_code.sh test_rvsim_fp.S
test_rvsim_fp_code.h rv64imd`): 625,963 checks, and mutation checks (deliberate bugs in the
simulator) were all caught.
- `rvsim.c` learns the D subset the compiler will emit: `fld fsd fadd.d fsub.d fmul.d
  fdiv.d fsqrt.d fsgnj.d fsgnjn.d fsgnjx.d fmin.d fmax.d feq.d flt.d fle.d fcvt.d.l
  fcvt.l.d fmv.d.x fmv.x.d`. Tested against the host's own `double` arithmetic.

### Step 3: front end
As built (delivered): see "REAL (front end)" in oberon/DESIGN.md. The checker accepts REAL
programs; `ob_gen` refuses any module in which REAL appears, until step 4, so nothing is ever
compiled as integers. Tests: test_check (REAL section), test_gen (the refusals), test_parse.
- Scanner: real literal to a `double` value (digits, `.`, digits, optional `E`+/-n);
  check overflow and underflow of the literal.
- Checker: REAL as a first-class type: assignment, comparison, `+ - * /`, unary minus,
  `ABS`, `FLT` (INTEGER to REAL), `FLOOR` (REAL to INTEGER, range-checked), `PACK/UNPK`
  (small, last), constant folding, REAL in records/arrays/value and VAR parameters/function
  results. No implicit INTEGER/REAL mixing (the report forbids it). `/` stays an error on
  integers (use DIV). REAL not allowed as FOR control variable, in CASE, in sets.
- Symbol files: the REAL type and signatures get a code; every `.sym` and every signature
  hash that mentions REAL changes (none exists today, so nothing old breaks).

### Step 4: code generator
As built: simpler than the text below. REAL values stay in the *integer* temporaries as raw
bits (no FP temporary file, no FP spill rules); an operation does `fmv.d.x`, the FP instruction
and `fmv.x.d` (see "REAL (code generator)" in oberon/DESIGN.md). `PACK` and `UNPK` are done too.
Tests: test_gen `test_real` (directed, all comparisons x all special values in five contexts,
storage and calls, PACK/UNPK against ldexp/frexp, 1200 random expressions against C) and
test_mod (REAL across modules). Ten deliberate bugs in the generator were all caught. The
"uses FP" code-file flag was not added (the lazy trap does the job).
- A second temporary file: `ft0..ft5`, with the same spill rules as the integer
  temporaries; one FP scratch (`ft6`/`ft7`).
- REAL literals: `li` of the 64 bits then `fmv.d.x` (no constant pool, no relocations).
- Loads/stores `fld/fsd`; arrays, records and open arrays of REAL; alignment 8.
- Calls: as in decision 3. Function results in `a0`.
- Comparisons produce the usual boolean via `feq/flt/fle`; NaN compares false (state in
  DESIGN.md that `x = x` is FALSE for NaN).
- Emit a code-file flag "uses FP" so that the loader/kernel can pre-enable FP for it
  (optional; the lazy trap works without it).
- Tests: generated code run in `rvsim` against C `double` results, as `test_gen` does for
  integers.

### Step 5: libraries and demos
As built: `Reals` (exact `ToSci`/`ToFixed`, `Parse`), `Math` (`sqrt exp ln sin cos arctan arctan2`),
`Out.Real/Fixed`, `In.Real`; demos `Mandel` (text picture + checksum), `Numeric` (about 90 checks with known
answers, prints NUMERIC OK), `FpSpin` and `FpPar` (four jobs doing self-checking FP work for 2 seconds, to be
run with `make run SMP=4`; they print FP OK). `Out` and `In` now import `Reals`, so the disk must be
refreshed with `make install-olib`. Host tests: test_mod `test_reals_lib` (conversions against printf/strtod,
Math against libm in ulps, special values) and `test_real_demos` (Numeric passes; Mandel byte-for-byte equal to
a C version). Deliberate bugs in Reals and Math were caught. `sqrt` is Newton in Oberon, not `fsqrt.d`
(no intrinsic was added).
- `Out.Real(x, digits)` and `In.Real`; correct decimal conversion is its own small piece
  of work (shortest-digits algorithms are long; a fixed-precision version first).
- A `Math` module in Oberon: `sqrt` (can use `fsqrt.d` through a compiler intrinsic or a
  Newton loop), `sin cos exp ln arctan`.
- Demos: `Mandel` (ASCII Mandelbrot, also a speed test for PAR-style runs on 4 harts) and
  `Numeric` (checks of sums, sqrt, rounding, NaN behaviour, results printed with fixed
  expected values).

### Step 6: documentation (done)
DESIGN.md has the REAL rules (front end, code generator, libraries); the REAL items are gone from the
open list.

### What QEMU found (after step 5)
Step 1 had been called tested, but `job_start` still copied the hart's `sstatus.FS` into every new job
(the plan said "FS = Off at job start" and the code did not do it). Jobs therefore started with the FP unit on, the
lazy-enable trap never ran, and jobs shared FP registers; the boot test passed only when the scheduling order
happened to hide it. Fixed by clearing FS in `job_start`; the boot test now also requires that the unit was
switched on exactly once per FP job. Lesson: a plan item is not done until the test would fail without it.

## 4. Risks / things to check
Outcome: QEMU's default CPU has F and D (`rv64imafdch` in the OpenSBI banner, no `-cpu` flag needed); migration was
exercised by `BIN/FPPAR` on 4 harts (jobs moved between cpus, no errors); printing is exact and compared with printf.
- Whether QEMU's default CPU really exposes F/D to S-mode without extra flags (the boot
  log will say); if not, add `-cpu rv64,f=on,d=on` to QEMUFLAGS.
- Migration of an FP-using job between harts: covered by the two-job self-test on 4 harts.
- Printing reals exactly is easy to get subtly wrong; keep the first version simple and
  test it against `printf("%.*f")` on the host.
- Kernel compile with clang needs `-march=rv64imafd` only for `fpu.S`; the C code keeps
  `-mabi=lp64` (soft-float ABI), so no FP registers are touched by C code.
