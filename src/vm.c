/* Sv39 page tables, the kernel address space and per-job address spaces.
 *
 * Every address space contains the same kernel mappings, shared by pointing
 * the first KERNEL_ROOT_ENTRIES root entries at the kernel's own tables. The
 * kernel is identity-mapped, so physical addresses of page-table pages and
 * data pages can be used directly as pointers in any space.
 *
 * Kernel root entries must be fully populated by kvm_init() before any job
 * space is created: a job copies those entries, so an entry that was empty at
 * that moment would stay empty for that job.
 */

#include <stddef.h>
#include <stdint.h>

#include "csr.h"
#include "dt.h"
#include "mem.h"
#include "memlayout.h"
#include "panic.h"
#include "pmm.h"
#include "vm.h"

#define PTE_LEAF     (PTE_R | PTE_W | PTE_X)
#define PTE_PPN_MASK ((1UL << 44) - 1)

#define PA2PTE(pa)  ((((uint64_t)(uintptr_t)(pa)) >> 12) << 10)
#define PTE2PA(pte) ((((pte) >> 10) & PTE_PPN_MASK) << 12)

/* Index into the table at the given level (2 = root, 0 = last level). */
#define VPN(va, level) (((va) >> (12 + 9 * (level))) & 0x1ff)

#define KERNEL_ROOT_ENTRIES (USER_BASE >> 30)
#define USER_ROOT_END       (USER_TOP >> 30)

#define SATP_MODE_SV39 (8UL << 60)

extern char __kernel_start[];
extern char __rodata_start[];
extern char __data_start[];

static pagetable_t kernel_root;

static void sfence_all(void)
{
    __asm__ volatile("sfence.vma zero, zero" ::: "memory");
}

/* Find the last-level entry for va, creating intermediate tables if alloc is
 * set. Returns NULL if a table is missing (and not allocating), if memory
 * runs out, or if a larger leaf mapping is in the way. */
static pte_t *walk(pagetable_t pt, uint64_t va, int alloc)
{
    for (int level = 2; level > 0; level--) {
        pte_t *pte = &pt[VPN(va, level)];

        if ((*pte & PTE_V) != 0) {
            if ((*pte & PTE_LEAF) != 0) {
                return NULL;
            }
            pt = (pagetable_t)(uintptr_t)PTE2PA(*pte);
        } else {
            if (!alloc) {
                return NULL;
            }
            pagetable_t next = pmm_alloc();
            if (next == NULL) {
                return NULL;
            }
            *pte = PA2PTE(next) | PTE_V;
            pt = next;
        }
    }
    return &pt[VPN(va, 0)];
}

int vm_map(pagetable_t pt, uint64_t va, uint64_t pa, uint64_t size,
           uint64_t perms)
{
    if (((va | pa | size) & (PAGE_SIZE - 1)) != 0 || size == 0) {
        panic("vm_map: unaligned or empty range");
    }
    if ((perms & PTE_LEAF) == 0 || ((perms & PTE_W) != 0 && (perms & PTE_R) == 0)) {
        panic("vm_map: bad permissions");
    }
    if (pt != kernel_root &&
        (va < USER_BASE || va + size < va || va + size > USER_TOP)) {
        return -1;
    }

    /* Set A (and D for writable pages) up front so the hart never needs to
     * update them, whether or not it supports hardware A/D updating. */
    uint64_t flags = (perms & (PTE_LEAF | PTE_U)) | PTE_V | PTE_A |
                     ((perms & PTE_W) != 0 ? PTE_D : 0);

    for (uint64_t off = 0; off < size; off += PAGE_SIZE) {
        pte_t *pte = walk(pt, va + off, 1);
        if (pte == NULL) {
            return -1;
        }
        if ((*pte & PTE_V) != 0) {
            panic("vm_map: page already mapped");
        }
        *pte = PA2PTE(pa + off) | flags;
    }
    return 0;
}

void vm_unmap(pagetable_t pt, uint64_t va, uint64_t size, int free_pages)
{
    if (((va | size) & (PAGE_SIZE - 1)) != 0 || size == 0) {
        panic("vm_unmap: unaligned or empty range");
    }

    for (uint64_t off = 0; off < size; off += PAGE_SIZE) {
        pte_t *pte = walk(pt, va + off, 0);
        if (pte == NULL || (*pte & PTE_V) == 0) {
            panic("vm_unmap: page not mapped");
        }
        if (free_pages) {
            pmm_free((void *)(uintptr_t)PTE2PA(*pte));
        }
        *pte = 0;
    }
    sfence_all();
}

uint64_t vm_translate(pagetable_t pt, uint64_t va)
{
    for (int level = 2; level >= 0; level--) {
        pte_t pte = pt[VPN(va, level)];

        if ((pte & PTE_V) == 0) {
            return 0;
        }
        if ((pte & PTE_LEAF) != 0) {
            /* A leaf at level 2 or 1 maps a 1 GiB or 2 MiB superpage. */
            uint64_t span = 1UL << (12 + 9 * level);
            return (PTE2PA(pte) & ~(span - 1)) + (va & (span - 1));
        }
        if (level == 0) {
            return 0; /* pointer entry at the last level is invalid */
        }
        pt = (pagetable_t)(uintptr_t)PTE2PA(pte);
    }
    return 0;
}

uint64_t vm_user_pa(pagetable_t pt, uint64_t va, uint64_t perms)
{
    uint64_t need = PTE_V | PTE_U | PTE_R | perms;
    pte_t *pte;

    if (va < USER_BASE || va >= USER_TOP) {
        return 0;
    }
    pte = walk(pt, va, 0);
    if (pte == NULL || (*pte & need) != need) {
        return 0;
    }
    return PTE2PA(*pte) + (va & (PAGE_SIZE - 1));
}

void kvm_init(void)
{
    uint64_t text = (uint64_t)(uintptr_t)__kernel_start;
    uint64_t rodata = (uint64_t)(uintptr_t)__rodata_start;
    uint64_t data = (uint64_t)(uintptr_t)__data_start;
    uint64_t ram_end = dt_ram_end();

    if (ram_end > USER_BASE) {
        panic("kvm_init: RAM reaches into the user address range");
    }

    kernel_root = pmm_alloc();
    if (kernel_root == NULL) {
        panic("kvm_init: out of memory");
    }

    /* Devices: one 1 GiB supervisor-only leaf covering 0x0 - 0x3fffffff
     * (UART, interrupt controllers, virtio). Coarse, and it also maps
     * address 0; a finer device map can replace it later. */
    kernel_root[0] = PA2PTE(0) | PTE_R | PTE_W | PTE_A | PTE_D | PTE_V;

    /* Kernel image with W^X, then everything after it as read/write data
     * (bss, boot stack, the page pool, the device tree). The firmware
     * region below __kernel_start is left unmapped on purpose. */
    if (vm_map(kernel_root, text, text, rodata - text, PTE_R | PTE_X) != 0 ||
        vm_map(kernel_root, rodata, rodata, data - rodata, PTE_R) != 0 ||
        vm_map(kernel_root, data, data, ram_end - data, PTE_R | PTE_W) != 0) {
        panic("kvm_init: could not build kernel page table");
    }
}

pagetable_t vm_kernel_root(void)
{
    return kernel_root;
}

void vm_activate(pagetable_t pt)
{
    uint64_t value = SATP_MODE_SV39 | ((uint64_t)(uintptr_t)pt >> 12);

    sfence_all();
    csr_write(satp, value);
    sfence_all();
}

void kvm_enable(void)
{
    vm_activate(kernel_root);
}

pagetable_t vm_new_space(void)
{
    pagetable_t pt = pmm_alloc();

    if (pt == NULL) {
        return NULL;
    }
    for (uint64_t i = 0; i < KERNEL_ROOT_ENTRIES; i++) {
        pt[i] = kernel_root[i];
    }
    return pt;
}

/* Free a table at the given level and everything below it. Any leaf found
 * means a mapping was left behind. */
static void free_tables(pagetable_t pt, int level)
{
    for (int i = 0; i < 512; i++) {
        pte_t pte = pt[i];

        if ((pte & PTE_V) == 0) {
            continue;
        }
        if (level == 0 || (pte & PTE_LEAF) != 0) {
            panic("vm_free_space: mapping still present");
        }
        free_tables((pagetable_t)(uintptr_t)PTE2PA(pte), level - 1);
    }
    pmm_free(pt);
}

void vm_free_space(pagetable_t pt)
{
    if (pt == kernel_root) {
        panic("vm_free_space: refusing to free the kernel space");
    }

    /* Only the job's own part; the kernel entries are shared. */
    for (uint64_t i = KERNEL_ROOT_ENTRIES; i < USER_ROOT_END; i++) {
        pte_t pte = pt[i];

        if ((pte & PTE_V) == 0) {
            continue;
        }
        if ((pte & PTE_LEAF) != 0) {
            panic("vm_free_space: mapping still present");
        }
        free_tables((pagetable_t)(uintptr_t)PTE2PA(pte), 1);
    }
    pmm_free(pt);
}
