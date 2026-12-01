/* Safe access to a job's memory. See uaccess.h. */

#include <stddef.h>
#include <stdint.h>

#include "mem.h"
#include "memlayout.h"
#include "pmm.h"
#include "uaccess.h"
#include "vm.h"

static int user_copy(pagetable_t space, uint64_t uva, uint8_t *kernel, uint64_t n, int to_user)
{
    if (n == 0) {
        return 0;
    }
    /* The range must lie wholly inside user space; the subtraction cannot
     * wrap because uva < USER_TOP. */
    if (uva < USER_BASE || uva >= USER_TOP || n > USER_TOP - uva) {
        return -1;
    }

    while (n > 0) {
        uint64_t pa = vm_user_pa(space, uva, to_user ? PTE_W : 0);
        uint64_t chunk = PAGE_SIZE - (uva & (PAGE_SIZE - 1));

        if (pa == 0) {
            return -1;
        }
        if (chunk > n) {
            chunk = n;
        }
        if (to_user) {
            memcpy((void *)(uintptr_t)pa, kernel, (size_t)chunk);
        } else {
            memcpy(kernel, (const void *)(uintptr_t)pa, (size_t)chunk);
        }
        uva += chunk;
        kernel += chunk;
        n -= chunk;
    }
    return 0;
}

int copy_from_user(pagetable_t space, void *dst, uint64_t uva, uint64_t n)
{
    return user_copy(space, uva, dst, n, 0);
}

int copy_to_user(pagetable_t space, uint64_t uva, const void *src, uint64_t n)
{
    return user_copy(space, uva, (uint8_t *)(uintptr_t)src, n, 1);
}
