# The Oberon-07 compiler: conventions

This fixes the choices that the compiler, the runtime and the OS share, so that
each step can be built without revisiting them. The compiler is a host program
written in C (`oberon/`), producing RVCF code files for this OS. The language is
Oberon-07 as in Wirth's report ("The Programming Language Oberon", revision of
2016), with the restrictions below.

## The language we accept

- The whole of the report's grammar: modules, `IMPORT` (with aliases), constants,
  types (arrays, records with extension, pointers, procedure types), variables,
  nested procedures, `IF`/`ELSIF`, `CASE` (integers, characters, and type tests on
  extended records and pointers), `WHILE` with `ELSIF`, `REPEAT`, `FOR` with `BY`,
  `RETURN` at the end of a function procedure. No `LOOP`, `EXIT`, `WITH` or
  type-bound procedures (the language does not have them).
- **No `SYSTEM` module.** `IMPORT SYSTEM` is an error. This is what makes the
  language memory-safe: no raw addresses, no unchecked conversions.
- **`REAL`** is a 64-bit IEEE double (a deliberate deviation from the report's 32 bits; there is
  no `LONGREAL`). See "REAL" below for the rules and the code. The plan is in docs/REAL-PLAN.md.

## Sizes and arithmetic

| Type | Representation |
| --- | --- |
| `INTEGER` | 64-bit signed |
| `BYTE`, `CHAR`, `BOOLEAN` | 8 bits (`CHAR` is Latin-1) |
| `SET` | 64 bits, members 0..63 |
| pointers, procedure values | 64-bit addresses |

- `+ - *` on `INTEGER` wrap (two's complement). This is defined, not undefined, and
  cannot harm memory safety.
- `DIV` and `MOD` follow the report: `x = (x DIV y) * y + (x MOD y)` with `0 <= x MOD y < y`,
  so the quotient rounds towards minus infinity. The report defines them only for a
  positive divisor; here a divisor of zero **or less** traps (trap 4), and a constant
  divisor of zero or less is a compile error. (A sign belongs to the whole term, so
  `-7 DIV 2` is `-(7 DIV 2)`; write `(-7) DIV 2` for the other reading.)
- Shift counts of `LSL`, `ASR`, `ROR` are taken modulo 64.
- `/` needs `REAL` operands (or two sets: symmetric difference); on integers it is an error ("use
  DIV, or FLT for real division").
  On sets, `+ - * /` are union, difference, intersection, symmetric difference; `-s` is
  the complement; `=`, `#`, `<=`, `>=` compare (`<=` means "is a subset of").
- A `BYTE` converts to `INTEGER` freely; an `INTEGER` assigned to a `BYTE` is range
  checked (compile error for a constant, trap 8 otherwise). `CHR(n)` is range checked
  the same way.
- A set element outside 0..63 in `{...}`, `INCL` or `EXCL` is a compile error for a
  constant and trap 8 otherwise; `x IN s` is simply FALSE for such an `x`.
- Decimal integer constants must fit in `INTEGER`. Hexadecimal constants are 64-bit
  two's-complement words (`0FFFFFFFFFFFFFFFFH` is -1). `CHAR` constants are 0..255.

## Runtime checks (all of these trap)

| Trap | Code | Cause |
| --- | --- | --- |
| 1 | index | array index out of bounds (including open arrays) |
| 2 | nil | dereference of `NIL` |
| 3 | guard | failed type guard |
| 4 | divide | `DIV` or `MOD` with a divisor of zero or less |
| 5 | case | `CASE` with no matching label, and no type match |
| 6 | assert | failed `ASSERT` |
| 7 | heap | `NEW` could not get memory |
| 8 | range | `CHR`, a `BYTE` assignment or a set element out of range, where the report leaves it undefined and we choose to check |

A trap ends the job with exit code `-(100 + code)`. A stack overflow runs off the
mapped stack and the kernel kills the job (exit code -1), which is safe.

## Memory

- **Heap.** `NEW` makes the system call `SYS_NEW` (17): `a0` = bytes, result = the address of
  that much zeroed memory (16-byte aligned) or 0. The kernel keeps one heap per job, a single
  region that starts at `IMAGE_HEAP_BASE` (USER_BASE + 1 GiB) and grows a page at a time up
  to 1 GiB, handing out memory in order and never reusing it. Pages come from the page
  allocator zeroed, so every pointer field starts as `NIL`. One call per `NEW` is slow;
  the allocation could be batched later without changing the generated interface.
- **No `DISPOSE`, no garbage collector at first.** The language has no way to free
  memory, so there are no dangling pointers. All of a job's pages are freed when it
  ends, which suits batch work. A collector can be added later for long-running jobs
  without changing the language.
- **Open arrays** exist only as parameter types, as in the report (Oberon-07 has no
  dynamic arrays: `POINTER TO ARRAY OF T` and `NEW(p, n)` do not exist). `NEW(p)` takes
  a pointer to a record or to a fixed-size array.

## Calling convention

- The standard RISC-V `lp64` integer convention: arguments in `a0`..`a7`, result in
  `a0`, `ra`, 16-byte-aligned `sp`, `s0` as frame pointer, `s1`..`s11` callee-saved.
  Using the standard one keeps assembly routines (the kernel library) easy to write.
- Records and arrays are passed by address. An open array also passes its length
  (one extra argument per dimension, after its address). A VAR record parameter also
  passes a tag, the address of the type descriptor of the record's dynamic type, in the
  next argument word (see "Pointers and type tests"). A value parameter of record
  or array type is copied by the callee.
- A nested procedure receives its static link (the frame address of its enclosing
  procedure) in `t5`. Only top-level procedures can be assigned to procedure
  variables or exported, as the report requires, so there are no closures and no
  static link is ever stored in a procedure value.

## What the checker decides

These are the points where the report leaves room, or where this system adds a rule.

- **Types are by name**, as in the report: two anonymous `ARRAY 3 OF INTEGER` types are
  different types, and two variables declared in one list share one type. Open arrays
  of equal element type and procedure types with equal parameter lists are equal.
- **Single-character strings** (`"x"`) are accepted wherever a `CHAR` is: assignment,
  comparison, case labels, arguments, `ORD`. A string of n characters is assignable to a
  `CHAR` array of length at least n+1.
- **Assignment** also allows: an extension record to a base record variable (the extra
  fields are dropped), a pointer to a base pointer, `NIL` to a pointer or procedure
  variable, a top-level procedure to a procedure variable with an equal parameter list,
  and an open array to a fixed array of equal element type (the length is checked when
  the program runs, trap 1).
- **Value parameters** of record or array type are copied by the callee. **VAR
  parameters** need a variable (not a constant, not an imported variable) of the same
  type, or for a record parameter any extension; an open-array parameter takes any array
  with the same number of dimensions and element type.
- **Imported variables are read-only**, including their fields and elements; going through
  a pointer (`M.p.f := 1`) is allowed. Record fields are visible outside their module
  only if marked `*`.
- **Type tests and guards** (`IS`, `p(T)`, type `CASE`) work on pointers and on VAR
  parameters of record type (see "Pointers and type tests" for how the dynamic type is known). In a type `CASE` the selector must be a plain variable, and
  inside an arm it has the arm's type. An arm has one type.
- **Integer `CASE`** labels must be constants and must not overlap.
- A **function result** must not be a record or an array. A function must end in
  `RETURN`; a proper procedure may not return a value. A function's value cannot be
  discarded by a call statement.
- A procedure that is declared inside another procedure cannot be assigned or passed as
  a value. Pointer targets may be declared later in the same `TYPE` section, nothing
  else may be used before its declaration.
- **Standard procedures**: `ABS ODD LEN LSL ASR ROR ORD CHR` (functions), `INC DEC INCL
  EXCL NEW ASSERT COPY` (proper). `COPY(x, v)` is `v := x` for `CHAR` arrays and strings;
  the result must fit, including the terminating 0 (trap 1 otherwise). `ASSERT(b)` and
  `ASSERT(b, n)` trap 6. `FLOOR FLT PACK UNPK` and the type `REAL` are checked (see "REAL"
  below). `IMPORT SYSTEM` is an error.
- Constant expressions are folded: integer and set arithmetic, comparisons, `ABS ODD
  LSL ASR ROR ORD CHR`, and `LEN` of a fixed array. `+ - *` wrap.

## The code generator (step 5)

`obgen.c` turns a checked module into RV64IM instructions (32-bit forms only, so the
simulator can run them). The code is position independent: calls are `jal` to labels,
module variables are reached with `auipc` + a load or store whose offsets are fixed up
by `ob_code_link` once the position of the data block is known. It is not optimised.

**Supported so far:** `INTEGER`, `BOOLEAN`, `CHAR`, `BYTE`; fixed and open arrays
(open arrays only as parameters, any number of dimensions); `SET`; strings; procedure variables; records including extensions (field
access, assignment, parameters); pointers to records and arrays, `NIL`, `NEW`, `IS`,
type guards and the type `CASE`; nested procedures; every statement; the standard
procedures `ABS ODD LEN LSL ASR ROR ORD CHR INC DEC ASSERT NEW INCL EXCL COPY`, and `REAL`
with `FLT FLOOR PACK UNPK` (see "REAL" below).
**Not supported:** the few limits reported as errors (more than 8 argument words, frames over 32 KiB).

**Registers.** Expression temporaries are `t0 t1 t2 t3 t4` and, as a sixth, `t6`; `t5`
is the scratch register and carries the static link into a call. `s0` is the frame
pointer, `a0`..`a7` carry arguments and the result. When an expression needs more than
five temporaries, the generator pushes the left operand on the stack while it computes
the right one, so any expression compiles.

**Frame**, below `s0`: -8 `ra`, -16 the caller's `s0`, -24 the static link, -32..-72
spill slots, then parameters (each is stored in its own slot; VAR parameters, open arrays
and value records or arrays hold an address), locals, and hidden loop limits. Locals are
reached through `s0`, so `sp` may move (pushed temporaries, argument blocks, the copy of
an open array passed by value). Live temporaries are saved in the spill slots around a
call. A frame is at most 32 KiB. **Open item for the kernel:** the stack must have an
unmapped region of at least that size below it (or the prologue must probe), so that a
large frame cannot step over the end of the stack into other memory; check this when the
loader maps the stack (step 7).

**Uninitialised locals.** Local variables of type integer, boolean, character or byte are
not cleared on entry (module variables are, because the loader zero-fills the data block):
reading one gives whatever was on the stack, which is allowed ("undefined") and harmless.
A local that is or contains a pointer (or a procedure value) is cleared in the prologue,
so that a garbage value can never be followed or called.

**Pointers and type tests (step 6).**
- A pointer is a 64-bit address, `NIL` is 0. Every dereference (`p.f`, `p^`, `p[i]`) first
  checks `p # NIL` and traps with code 2. Pointers compare with `=` and `#` as addresses.
- Every heap object is preceded by an 8-byte header holding the address of its type
  descriptor (0 for an array). `NEW(p)` asks the kernel for `size + 8` bytes, stores the
  descriptor of `p`'s record type in the header, and sets `p` to the address after it. The
  header is not part of the record, so copying records (`p^ := q^`) cannot change a tag.
- A descriptor is a block of 64-bit words in the code, 8-byte aligned, after the last
  procedure: first `n`, the number of record types in the chain from the root record down to
  this one, then the `n` **identities** of that chain, root first. An identity is the
  FNV-1a hash of `Module.TypeName` (a record that is the type of a variable, or has no
  name, is named `Module.$Var` or `Module.$anonN`). A type test against record `T` at depth
  `m` checks `n >= m` and that the `m`-th identity equals `T`'s. Because identities are
  values, not addresses, a descriptor in one module and the test in another agree without
  relocation or import slots, and two separately compiled modules need nothing but the
  symbol file to compute the same identity. **Caveat:** a 64-bit hash can collide; two
  differently named types with the same hash would be taken as one. A chain is at most 64
  records long (checked at compile time). The module name is part of the text, so renaming a module changes its types' identities (and its export signatures, so the binder refuses clients built against the old name).
- **Meaning of the tests.** `p IS T` is false for `NIL`. A guard `p(T)` lets `NIL` through
  (it is `NIL` still, and dereferencing it traps with 2); a failed guard traps with 3. In a
  type `CASE`, arms are tried in order and the first match wins; `NIL`, or an object matching
  no arm, traps with 5. A test against the static type itself (always true) is just `# NIL`.
- **VAR record parameters** carry a hidden tag as a second argument word and a second slot
  in the frame. The caller passes: for `p^` the header of the heap object; for a VAR
  record parameter of its own (or a guard of one) the tag it received; otherwise the
  descriptor of the variable's declared type. That is how `r IS T` and `r(T)` work on a VAR
  parameter, and why `Describe(c^)` sees the extension that `c` really points to.
- The checker only allows pointers to records and to arrays.

**Calls.** Arguments go in `a0`..`a7`, so a procedure has at most 8 argument words (an
open array takes one word for its address and one per dimension for the lengths). If an argument contains a call, all arguments
are first evaluated into a block on the stack. A value record or array is passed by
address and copied by the callee; an open array passed by value is copied onto the stack
(at most 32 KiB, else trap 7).

**Multi-dimensional open arrays.** `ARRAY OF ARRAY OF T` (as the report allows only for
formal parameters) passes the address and one length word per open dimension, outermost
first; the callee stores them in consecutive frame slots. `LEN(a, d)` loads slot d. `a[i]`
is checked against length 0, then multiplied by the product of the inner lengths and the
leaf element size (the multiplications use `t5` as scratch); `a[i]` as an argument,
or `a[i, j]` with a row of a matrix, uses the row's own address with the next lengths. A fixed
multi-dimensional array passes its constant lengths. A value matrix is copied onto the stack
(product of lengths times leaf size, at most 32 KiB, else trap 7); a callee that changes
its value parameter never changes the caller's array.

**Sets.** `SET` is a 64-bit word, members 0..63. `+ - * /` are `or`, `and not`, `and`,
`xor`; unary `-` is `not`; `{a..b}` is built from shifts with a run-time check that
the members are in 0..63 (trap 8); `x IN s`, `s1 <= s2`, `s1 >= s2`, `=` and `#` are
compare-free. `INCL`/`EXCL` check the element too.

**Strings.** `=  #  <  <=  >  >=` on `ARRAY OF CHAR` and string literals are lowered to a call
of a hidden helper `Cmp(a, b: ARRAY OF CHAR): INTEGER` (-1, 0, 1, comparing up to the NUL or
the end of the shorter array); `COPY(x, v)` to a hidden `Copy`. The helpers are emitted once
per module, before the trap stubs, only when used.

**Procedure variables.** A procedure value is the address of its code (`auipc`, so position
independent); `NIL` is 0. Calling through a variable evaluates it first, traps with 2 if it
is NIL, then makes the arguments as for any call and does `jalr` through `t5`. Only top-level
procedures can be assigned, so there is no static link to pass.

**Traps** jump to one stub per trap code at the end of the module; the stub makes the
`EXIT` system call with `-(100 + code)`. All conditional jumps are an inverse branch over a
`jal`, so a body may be as large as 1 MiB (a known inefficiency: the code is larger than
it needs to be).

**Evaluation order.** The report leaves it open. Operands are evaluated left to right;
for `INC(a[i], n)` and assignments the value is evaluated before the designator.

**Testing.** `test_gen.c` compiles Oberon text and runs it in the simulator: 3000 random
integer expressions and 1500 random boolean expressions (with short-circuit side
effects) against a separate C implementation, plus directed programs for control flow,
procedures and static links, arrays, records, `BYTE` and range traps, register pressure,
frame and data limits, and the unsupported-feature errors. `obc --run FILE.mod PROC ARGS`
runs a module the same way. `oberon/test_mod.c` compiles modules separately to code files and
symbol files, binds them with a host binder, runs them, and checks that changed signatures,
types and constants are refused.

## Mapping a module to a code file

- One module is one RVCF code file. A module with a body and no exports compiled as
  the main program is a **program** (entry = the body). Any other module is a
  **library**.
- **Initialisation.** A module's body is compiled as a hidden exported procedure `$init`
  and a flag in the module's data. `$init` first calls the `$init` of every module the
  module imports directly, then (if the flag is clear) sets the flag and runs its own body,
  so a diamond of imports runs each body once. A program's entry stub (4 words after the
  code) calls its `$init` and then does `EXIT(0)`; a library has no entry. Oberon forbids
  import cycles, so this is well founded.
- **Exported procedures** become RVCF code exports; the caller has one import slot per
  procedure it uses, and calls through it (`ld t5,slot; jalr ra,0(t5)`).
  **Exported variables** are RVCF *data* exports (`RVCF_EXP_DATA` in the export flags; the
  offset must lie inside a segment): the importer's slot holds the variable's address and
  every access loads the address first. Importers may not assign. Constants and types are
  compile-time only and travel in the symbol file.
- **Signature hash.** The RVCF signature of an export is the canonical text of its
  declaration (`Lib.Add(INTEGER,INTEGER):INTEGER`, `Lib.counter:INTEGER`), with record
  types expanded structurally (field names and types, bases), hashed with FNV-1a. A
  module that exports any constant or type also exports `$types`, whose signature is the
  text of all of them. Every importer of it imports `$types` too, so changing an exported constant or a type
  makes the binder refuse the old client even when it uses no procedure of that type.
  (A module with no exported constants or types has no `$types`.)
- **Symbol file.** `Name.sym`, written by `obc --compile` next to the code file, is
  Oberon-like text: the exported constants, types, variables and procedure *headings*
  (no bodies). It is read by the ordinary parser in "symbols" mode and checked by the
  ordinary checker, so there is no second format. Importers use `Name.sym` if present,
  else `Name.mod`, and the code generated against either is identical (tested). Writing the
  symbol file of a module read from a symbol file gives the same text (tested).
- **Binding** (src/bind.c, mirrored by the host binder in `oberon/test_mod.c`): each import
  names a library, an entry and a signature hash; the binder matches the export by name and
  hash and writes `lib_base + offset` into the slot. A library that is not
  compiled from Oberon, such as `Kernel`, must therefore also export `$init` (a `ret`) for an
  Oberon importer, and `$types` if it exports constants or types, with the hashes the
  compiler computes. `obc --kernel` does this by taking every signature from the compiler.
- **Code file layout.** Text segment at 0 (code, descriptors, entry stub), R+X; data
  segment at the next page (variables, initialised flag, import slots), R+W, zero-filled
  so it occupies no file space. Nothing is relocated: code is position independent
  (`auipc` to the data). The image is at most 512 KiB; `obc` rejects larger modules.
  `ob_rvcf` checks its own output with `rvcf_open`, the kernel's validator.

## Strings

String literals work as arguments for `ARRAY OF CHAR` parameters (the length passed is the
characters plus the NUL, as `LEN("abc")` is 4 in Oberon-07) and as the right side of an
assignment to a `CHAR` array (the characters and the NUL are copied; the rest of the array is
left alone; the checker has already refused a string that does not fit). A named string
`CONST` works the same way, and a one-character string is a `CHAR` wherever one is needed.
The literals sit in the code segment after the descriptors, one copy of each distinct text,
reached with `auipc`/`addi` like descriptors. They are read-only: a value parameter is
copied by the callee, and a `VAR` parameter cannot take a literal. Strings are compared with
the relations (see "Strings" under the code generator); `Strings.Compare` and `Strings.Equal` are
still there for code that wants them as procedures.

## The kernel library

Oberon code reaches the console, files and jobs through the library module `Kernel`, whose
procedures are the system calls. There is no assembler source: `obc --kernel DIR` writes
`Kernel.rvcf` and `Kernel.sym` from `oberon/obkernel.c`, which holds the interface as
Oberon text (one place) and the code as machine words from four templates. The exported
signatures are computed from that text by the compiler's own `ob_signature`, so an importer
always agrees with the library file (and the `$init` and `$types` exports that an Oberon
importer needs are generated too).

| Procedure | System call | Notes |
|---|---|---|
| `PutChar(c)`, `Exit(code)`, `Yield()`, `Close(h)`, `Seek(h, offset, whence)`, `List(index, VAR info)`, `GetId()` | the call itself | the Oberon argument registers are the system call's |
| `Open(name, flags)`, `Stat(name, VAR info)`, `Create(name, kind, recSize)`, `Remove(name)`, `Stamp(name)`, `Spawn(name, arg, VAR msg)` | the call | `name` is a NUL-terminated string; the library finds its length (at most the array's) |
| `Read(h, VAR buf, off, n)`, `Write(h, VAR buf, off, n)` | the call, on `buf[off..off+n)` | Oberon has no sub-arrays, so the offset is an argument; a negative `off` or `n`, or `off` past the end, gives `EInval`; an `n` that runs past the end is cut to fit. Kernel cannot be used to touch memory outside an array |
| `Wait(id, VAR code)` | `SYS_WAIT` | the exit code is stored through `code` when the call succeeds |

`Info` is the record `SYS_STAT` fills (72 bytes): `size`, `kindFlags` (kind in the low 32 bits,
flags in the high 32), `recBlocks` and `name`. The constants (`OpenRead`, `SeekEnd`,
`KindCode`, `FlagStamped`, `ENoEnt`, ...) are in the symbol file. `SYS_NEW` is not exported: only
compiled `NEW` uses it. An error is a negative result, as in the system call interface.

**Standard library** (`oberon/lib`, ordinary Oberon): `Strings` (`Length`, `Copy`, `Append`,
`Compare`, `Equal`, `Pos`, `IntToStr`, `StrToInt`; everything is cut to fit and nothing
writes outside an array), `Out` (`Char`, `String`, `Ln`, `Int(x, width)`, `Hex`, `Bool`,
`Real(x, digits)`, `Fixed(x, width, decimals)`), `In` (`Line`, `Int`, `Real`), `Files` (`Exists`,
`Size`, `Kind`, `Flags`, `ReadFile`, `WriteFile`), `Reals` (the text conversions behind
`Out.Real` and `In.Real`) and `Math` (`sqrt exp ln sin cos arctan arctan2 IsNaN IsInf`, the constants
`pi e` and the variables `inf nan`). `oberon/examples/Hello.mod` uses the first ones; `Numeric.mod`
checks the REAL ones with known answers.

**Reals.** Printing is exact: `ToSci(x, n, s)` and `ToFixed(x, d, s)` work out every decimal digit
of the double (from `UNPK`, a 53-bit integer times a power of two, turned into decimal limbs of 10^9)
and round that exact value to nearest, ties to even, so the text is what C's `printf("%.*E")` and
`("%.*f")` give (the tests compare thousands of values with printf). `Parse` reads
`[+-]digits[.digits][E[+-]digits]`: the result is the nearest double when there are at most 15
significant digits and the decimal exponent is within 22, and within an ulp or two otherwise. The module's
body does no REAL arithmetic (its tables are built on first use), so a job that imports `Out` only to
print integers never switches the FP unit on.

**Math.** Plain Oberon: `sqrt` is Newton's method on the mantissa (within one ulp); `exp`, `ln`, `sin`,
`cos`, `arctan` reduce the argument and sum a short series (within about four ulp in the tests). `sin`
and `cos` give NaN for an argument of 1.0E+6 or more in size.

**On the disk.** A program names a library by its module name, so each library is stored
under that exact name (`Kernel`, `Strings`, `Out`, ...), stamped. `make olib` builds them into
`build/olib`; `make install-olib` also stores them, and `Hello` as `BIN/HELLO`, on the disk
image (`tools/build_olib.sh`).

**Open items.** A job's single start argument (`a0` at entry) is lost: the entry stub does
not pass it on, so an Oberon program cannot read what `Spawn` gave it. The libraries need
their module names at the top of the file system. Neither is hard to change but both need
a decision about names and about how the shell passes arguments.

## Testing generated code

`oberon/rvsim.c` is an RV64IM simulator for the host. The code generator's tests run its
output there: they load the code into a block of memory, set up `sp`, `ra` and the
arguments, and run a function to its return. It implements the 32-bit instructions of
RV64I and M only, which is all the code generator emits (no compressed code). It is
strict: a misaligned load, store or jump, an access outside memory, or an unknown
instruction stops the run with a fault that names the instruction, so a generator bug
cannot hide behind forgiving hardware. `ECALL` goes to a callback, which is where the
tests provide the system calls.

## Build order

1. This note. 2. Scanner, parser and tree. 3. Types and checking. 4. A host-side
RV64 simulator, to run generated code in tests. 5. Code generator (integer subset,
arrays, records, nested procedures) - done. 6. Pointers, type extension tests and `NEW`
(with the kernel's `SYS_NEW` heap call) - done.
7. Modules, symbol files and RVCF output (`obc --compile`, `test_mod`) - done.
8. The `Kernel` library, string literals and a small standard library (`Strings`, `Out`, `In`,
`Files`) - done. 9. `SET`, string comparison and `COPY`, procedure variables, multi-dimensional open arrays and a
larger test suite - done. 10. `REAL`: kernel FP state, simulator, front end, code generator, libraries - done
(docs/REAL-PLAN.md).

## REAL (front end)

- **Literals:** `digits "." {digits} ["E" ["+"|"-"] digits]`, read with `strtod` (so correctly
  rounded). A literal too large for a double is an error ("the real constant is too large"); one
  that rounds to zero although it has a nonzero digit is an error too ("too small"). Subnormals are
  accepted. There are no infinity or NaN constants.
- **Constants:** the 64 bits of the double live in `cval` (and `val` of a constant object). Constant
  expressions are folded with host `double` arithmetic: `+ - * /`, unary `- +`, `ABS`, `FLT`,
  `FLOOR` and the six comparisons. A folded result that overflows ("this constant expression is
  too large for REAL"), a constant divisor of zero, and a `FLOOR` result outside the INTEGER range
  are errors; anything else a program computes at run time follows IEEE (no traps), except `FLOOR`,
  which traps when the value does not fit.
- **Types:** no implicit conversion in either direction and no mixing in an operator ("INTEGER and
  REAL cannot be mixed with +: use FLT or FLOOR"). `FLT(i)` is INTEGER to REAL, `FLOOR(x)` REAL to
  INTEGER (rounding down). `ABS` takes either. `PACK(VAR x: REAL; n: INTEGER)` and
  `UNPK(VAR x: REAL; VAR n: INTEGER)` are as in the report. REAL is not allowed as a FOR variable,
  CASE selector, set element, or array length. Records and arrays of REAL have size 8 and
  alignment 8.
- **Symbol files** write a REAL constant with 17 significant digits (`%.17E`, sign as a unary
  minus so that -0.0 survives), which reads back as the same bits.

## REAL (code generator)

- **Representation.** A REAL is the 64 bits of the double everywhere except inside one
  operation: in integer registers, in the frame, in records and arrays (size 8, alignment 8),
  and in the argument and result registers (`a0..`, as for INTEGER, so signatures, the Kernel
  library and the binder are unchanged). Loads, stores, calls, spills and array indexing
  therefore need no special case.
- **Operations** move the operands into `f0`/`f1` with `fmv.d.x`, compute, and move the result
  back with `fmv.x.d`: `fadd.d fsub.d fmul.d fdiv.d` for `+ - * /`, `fcvt.d.l` for `FLT`.
  Nothing stays in an FP register between operations, so there is no FP register allocation
  and no FP spilling. A literal is `li` of its bits. `ABS` clears and unary minus flips the
  sign bit in an integer register. Rounding is the dynamic mode (nearest unless the program
  changed fcsr).
- **Comparisons** use `feq.d flt.d fle.d` (`>` and `>=` swap the operands). A comparison with
  a NaN is FALSE, except `#`, which is TRUE; so `x = x` is FALSE for a NaN. A REAL comparison
  is always computed as a value and then tested, never turned into the opposite branch
  ("`~(a < b)`" is not "`a >= b`" for a NaN).
- **`FLOOR`** clears `fflags`, converts with `fcvt.l.d` rounding down, and traps (range, trap 8)
  when the invalid flag is set: the value is NaN, an infinity, or outside -2^63 .. 2^63-1.
- **`PACK(x, n)`** multiplies by 2^n in steps of at most 2^1000 (n is limited to +-3000 first),
  so it is the IEEE product except that a subnormal result may be rounded twice.
  **`UNPK(x, n)`** gives 1 <= |x| < 2 and the exponent; a subnormal is scaled by 2^54 first. For
  0, an infinity and a NaN, x is unchanged and n is 0. Both evaluate their arguments twice
  (once to read, once to write), so an argument that contains a function call is refused.
- **The unit is enabled lazily:** the first FP instruction of a job traps once and the kernel
  switches the FP unit on for that job (src/fpdecode.c, src/fpu.c). A job that never uses REAL
  never has FP state.
