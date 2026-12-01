# Plan: descriptor arrays (Burroughs style) for the kernel and Oberon

Status: decisions 1-2 accepted (no new language syntax: a library, `Arrays`; indexing inlined by
the compiler). **Step 1 is built and tested on the host** (QEMU check pending); steps 2-5 are not
started. Facts below were checked in the source (src/syscall.h, memlayout.h, loadimg.h, event.h),
except where marked "to check".

## 1. The idea

On the Burroughs machines an array was not a block of memory the program pointed into. The MCP
owned it, and the program held a *descriptor*: where the data is, how long it is, what you may
do with it. Every access went through the descriptor and was bounds checked. The MCP could
change the length (ALGOL `RESIZE`) and move the data, because nobody held a raw address. Two
processes holding descriptors to the same array shared memory.

Here:

- The kernel owns array storage. A job holds a small integer handle, like an event handle.
- A descriptor for each handle sits in a read-only page in the job's address space. Compiled code
  reads it directly and checks the index itself. No system call per access.
- `Arrays.Resize` is a system call. The kernel changes the length, maps or unmaps pages, and
  updates every descriptor that refers to the array.
- A named array can be opened by several jobs. Each gets the same physical pages mapped into its own
  address space. This is the first memory sharing in the system, and the MMU enforces it.

## 2. Decisions

1. **Syntax (accepted):** no change to the language. `Arrays` is a module. Most of its procedures
   are ordinary library calls (open, resize, close). `Get`, `Put` and `Len` are known to the
   compiler, which emits them inline (the way `SYSTEM` procedures work in other Oberons). The
   handle type is `Arrays.Array` (an INTEGER; Oberon has no opaque types).
2. **Indexing (accepted):** inline in generated code. Descriptor read, one compare, one load or
   store.
3. **Concurrent resize:** the kernel serializes resizes under the big lock. Every access reads
   the descriptor fresh, so a reader sees either the old length or the new one. A resize that
   shrinks must not free pages while another hart can still use them (see risk A).
4. **Stale index after a shrink:** an index beyond the new length takes the ordinary bounds trap
   (trap 1). If a shrink wins a race against an access already past its check, the access hits an
   unmapped page; a page fault inside the array window is reported as the same bounds trap.
5. **Limits (proposed):** 16 handles per job, 32 arrays system-wide, at most 1 GiB per array,
   element size 1 byte or 8 bytes. All limited by free RAM. To be tuned after step 1.

Element kinds: *bytes* (CHAR, BYTE, BOOLEAN) and *words* (INTEGER, REAL, SET). No pointers are
ever stored, so a program that views an array with the wrong kind only confuses its own data
and cannot leave the array.

## 3. Design

### 3.1 Address space (Sv39, USER_BASE = 4 GiB, USER_TOP = 256 GiB)

    USER_BASE + 0x0000_0000   program image, libraries, stack  (existing)
    USER_BASE + 0x4000_0000   heap, up to 1 GiB                (existing, IMAGE_HEAP_BASE)
    USER_BASE + 0x8000_0000   descriptor page (read-only for the job): 16 descriptors x 32 bytes
    USER_BASE + 0x1_0000_0000 array window: 16 slots of 1 GiB of address space each

Each handle owns a fixed slot. Growing never moves data: the kernel maps more pages at the
end of the slot. The window costs address space only, not memory. Pages are allocated one at a time,
zeroed.

### 3.2 Descriptor (32 bytes, kernel-written, user read-only)

    +0   base     address of element 0 (the slot start; 0 if the handle is free)
    +8   nbytes   current length in bytes (0 if free, so every access traps)
    +16  elsize   1 or 8
    +24  flags    ARRAY_READONLY, ARRAY_SHARED

Compiled `Get`/`Put` for a word element:

    slli  t0, h, 5                # h * 32
    ld    t1, DESC+8(t0)          # nbytes   (DESC is a constant address, built with lui/addi)
    srli  t1, t1, 3               # length in words
    bgeu  i, t1, trap_bounds      # unsigned: also catches negative i
    ld    t2, DESC(t0)            # base
    slli  t3, i, 3
    add   t2, t2, t3
    ld/sd ...

About eight instructions. A byte access skips the shifts. Because the check is in bytes, an
access with the wrong element kind cannot run past the end. `Len` is the same load and shift.
Read-only rights are enforced by the MMU (pages mapped R only), not by code: a `Put` into a
read-only array faults, and the fault is reported as trap 1.

### 3.3 Kernel objects

A table of `MAX_ARRAYS` objects (like event.h): name (or none for a private array), length,
list of physical pages, reference count, and the list of (job, handle) attachments. Opening by name
with `ARRAY_CREATE` makes the object if there is none, as events do. A private array has no name.
The object goes away when its last handle is closed or its last job exits, and its pages go back
to the page allocator.

### 3.4 System calls (numbers continue after SYS_TICKS = 25)

    SYS_ARRAY_OPEN   26  a0 = name, a1 = name length (0 = private), a2 = flags
                         (ARRAY_CREATE, ARRAY_READONLY, ARRAY_BYTES), a3 = initial length in elements.
                         Returns a handle, or E_NOMEM / E_NOENT / E_FULL.
    SYS_ARRAY_RESIZE 27  a0 = handle, a1 = new length in elements. Returns 0 or E_NOMEM / E_ACCESS.
    SYS_ARRAY_CLOSE  28  a0 = handle. Returns 0.

Checked: the system call path passes five arguments (a0..a4), so four is fine. Step 1 accepts
only private arrays (`a1 = 0`); a name, or `ARRAY_READONLY`, gives E_INVAL until step 2.

Resize steps, under the big lock:

- **Grow:** allocate and zero the new pages, map them in every attached job, then publish the new
  `nbytes` in every attached descriptor (pages first, length second).
- **Shrink:** publish the smaller `nbytes` first, unmap the pages in every attached job, make every
  hart drop its stale translations (risk A), then free the pages. Zero the tail of the last kept
  page so that a later grow shows zeros, as `NEW` does.

### 3.5 The `Arrays` module (Oberon side)

    TYPE Array = INTEGER;
    PROCEDURE New (n: INTEGER; bytes: BOOLEAN): Array;     (* private array *)
    PROCEDURE Open (name: ARRAY OF CHAR; n: INTEGER; bytes, readonly: BOOLEAN): Array;
    PROCEDURE Resize (a: Array; n: INTEGER);               (* traps on failure *)
    PROCEDURE Close (a: Array);
    PROCEDURE Len (a: Array): INTEGER;                     (* inline *)
    PROCEDURE Get (a: Array; i: INTEGER; VAR x: <scalar>); (* inline, any scalar x *)
    PROCEDURE Put (a: Array; i: INTEGER; x: <scalar>);     (* inline *)

`Get`/`Put` take any scalar type, with the element size taken from the static type of `x`, like the
`SYSTEM` procedures in other Oberons. A function form (`Arrays.Int(a, i)`, `Arrays.Real(a, i)`,
`Arrays.Char(a, i)`) is easy to add if you find `Get` with a VAR parameter clumsy in expressions.
The loader's signature hashes are not affected: the inlined procedures are not exported code.

## 4. Risks

A. **TLB shootdown (the serious one).** Jobs run on other harts while the kernel holds the big
   lock. If job B shrinks a shared array and a stale translation stays in the TLB of the hart running
   job A, A could write into a page that is already free and owned by someone else. That would
   break isolation. Before freeing, the kernel must run `sfence.vma` on every hart that may run an
   attached job (an IPI, or SBI `RFENCE` from OpenSBI). To check: whether the kernel has an IPI
   path already; the SMP plan did not need one. If it needs building, it is its own step.
B. **Handle and descriptor lifetime.** A closed handle must leave its descriptor all-zero, and its
   slot unmapped, before the number can be reused. Job exit must close every handle (as events do).
C. **Memory exhaustion.** QEMU RAM is small. Allocation failure must give `E_NOMEM` and leave the
   array as it was (grow all-or-nothing: allocate everything first, then map).
D. **Compiler size.** `Get`/`Put` for the scalar types, with REAL going through integer registers
   as it does today, is about 150 lines in obgen.c. Open arrays and ordinary arrays are untouched.

## 5. Steps

Each step ends delivered and tested (host tests with ASan/UBSan first; QEMU check by you).

1. **Kernel: private arrays (built).** As built: src/array.c, src/array.h; the constants are in
   syscall.h (`ARRAY_DESC_VA` 0x1_8000_0000, `ARRAY_WINDOW_VA` 0x2_0000_0000, `ARRAY_SLOT` 1 GiB,
   16 handles per job, 32 arrays in the system). An array's pages are listed in a two-level
   directory in the kernel (a page of pointers to pages of page addresses), so a small array costs
   two extra pages and a 1 GiB one costs 0.4% extra. Mappings never own pages; the table entry
   does. A page fault in the window ends the job with exit code 1 (the Oberon index trap), after
   printing `[job N: array index out of range]`; a fault on the descriptor page is an ordinary
   kill. `job_release` closes all handles and frees the descriptor page. Tests: `make hosttest`
   runs tools/hosttest_array.c (failure injection at every allocation and mapping, directory
   edges at 512 and 1024 pages, and the boot-test program itself on the simulator with the pages
   really aliased, so it faults like the hardware); the boot self-test has a new "arrays" section
   with three runs of `user_array` (full test; read one element past the end: exit code 1; store
   into the descriptor page: exit code -1) and a leak check. Original plan text: Object table, descriptor page, slot mapping, `OPEN`/`RESIZE`/
   `CLOSE`, cleanup at job exit, trap on fault in the window. TLB shootdown for shrink if risk A
   shows it is needed here (it is, as soon as SMP runs two jobs in one array; for one job the
   local `sfence.vma` is enough, so the shootdown can wait for step 2). Boot self-test with an
   embedded blob: grow, write, shrink, regrow and see zeros, index past the end gives the bounds
   trap, leak check on page counts.
2. **Kernel: shared named arrays.** Attach in a second job, read-only open, resize seen by both,
   shootdown. Boot self-test with two blobs, one on each hart.
3. **Compiler.** The `Arrays` pseudo-module in obcheck.c, inline `Get`/`Put`/`Len` in obgen.c,
   bounds trap code. Host test machine rvsim.c gets a descriptor page and the three calls so that
   generated code can be run on the host. Fuzz against a reference model.
4. **Library and examples.** `Arrays.mod` (the ordinary calls, over the Kernel library), plus
   `Sieve.mod` (grows its array), `ArrayPipe.mod` (two jobs, a shared array plus an event for
   "data ready", the first real use of sharing).
5. **Stress and docs.** One job resizing in a loop while another reads, on 4 harts, ten boots in
   a row as before; DESIGN.md and this file updated.

## 6. Not planned

- Arrays of pointers or records with pointers (there are none without a garbage collector).
- Multi-dimensional arrays by descriptor (an array of descriptors can be written in the library
  later).
- A fair rule for who may resize a shared array (any attached job with write rights may).
- Giving memory back from `SYS_NEW` (stays a bump allocator; arrays are the way to get memory back).
