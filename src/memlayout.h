#ifndef MEMLAYOUT_H
#define MEMLAYOUT_H

/* Physical memory is not described here: the RAM region, its size and the
 * reserved ranges come from the device tree (see dt.h). */

/* Virtual address space layout (Sv39, low half only).
 *
 *   0x0000000000 - 0x00ffffffff   kernel: identity-mapped devices and RAM,
 *                                 supervisor-only, shared by every job
 *   0x0100000000 - 0x3fffffffff   job: private user mappings
 *
 * The split falls on a root-table boundary (1 GiB per root entry), so the
 * first four root entries are the shared kernel part and the rest belong to
 * the job. RAM must therefore end below USER_BASE; kvm_init checks this. */
#define USER_BASE 0x0100000000UL
#define USER_TOP  0x4000000000UL

/* A job's initial stack pointer: one stack page sits just below this, 1 MiB
 * above the program image at USER_BASE. */
#define USER_STACK_TOP (USER_BASE + 0x100000UL)

#endif /* MEMLAYOUT_H */
