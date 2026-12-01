#ifndef VM_H
#define VM_H

#include <stdint.h>

/* Sv39 page-table entry bits. */
#define PTE_V (1UL << 0) /* valid */
#define PTE_R (1UL << 1) /* readable */
#define PTE_W (1UL << 2) /* writable (requires R) */
#define PTE_X (1UL << 3) /* executable */
#define PTE_U (1UL << 4) /* accessible from U-mode */
#define PTE_G (1UL << 5) /* global */
#define PTE_A (1UL << 6) /* accessed */
#define PTE_D (1UL << 7) /* dirty */

typedef uint64_t pte_t;
typedef pte_t *pagetable_t;

/* Build the kernel page table: devices, then the kernel image with
 * W^X permissions, then the rest of RAM read/write. Paging stays off. */
void kvm_init(void);

/* Turn on Sv39 with the kernel page table. */
void kvm_enable(void);

pagetable_t vm_kernel_root(void);

/* New address space for a job: an empty user part, with the shared kernel
 * mappings already linked in. Returns NULL if out of memory. */
pagetable_t vm_new_space(void);

/* Frees the page-table pages of a job space. All user mappings must already
 * be unmapped; a mapping still present is a panic. */
void vm_free_space(pagetable_t pt);

/* Map [va, va+size) to [pa, pa+size) with the given PTE_R/W/X/U bits. All
 * three must be page aligned. In a job space the range must lie within
 * [USER_BASE, USER_TOP). Returns 0, or -1 if out of memory or out of range
 * (mappings made before the failure are left in place). */
int vm_map(pagetable_t pt, uint64_t va, uint64_t pa, uint64_t size,
           uint64_t perms);

/* Remove mappings made by vm_map; optionally return the pages to pmm. */
void vm_unmap(pagetable_t pt, uint64_t va, uint64_t size, int free_pages);

/* Physical address for a virtual address, or 0 if unmapped. (Virtual
 * address 0 maps to physical 0 in the kernel space, so 0 is only reliable
 * as "unmapped" for other addresses.) */
uint64_t vm_translate(pagetable_t pt, uint64_t va);

/* Physical address for a byte of user memory, but only if the page is a user
 * page (PTE_U) that allows reading and every access in perms (PTE_W, or 0 for
 * a read). Returns 0 if va is outside [USER_BASE, USER_TOP), unmapped, a
 * kernel page, or lacks a permission. This is how the kernel checks a pointer
 * a program passes in a system call. */
uint64_t vm_user_pa(pagetable_t pt, uint64_t va, uint64_t perms);

/* Make pt the active address space. */
void vm_activate(pagetable_t pt);

#endif /* VM_H */
