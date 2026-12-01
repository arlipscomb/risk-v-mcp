#ifndef LOCKCHECK_H
#define LOCKCHECK_H

/* LOCK_CHECK() at the top of a function that may only run with the kernel lock held
 * (see cpu.h): the kernel panics, naming the function, if the hart does not hold it.
 * On the host (the tests) it does nothing. */
#ifdef __riscv
void kernel_lock_check(const char *where);
#define LOCK_CHECK() kernel_lock_check(__func__)
#else
#define LOCK_CHECK() ((void)0)
#endif

#endif /* LOCKCHECK_H */
