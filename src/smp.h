#ifndef SMP_H
#define SMP_H

/* Start the other harts (after the MMU and the timer are up). Each switches to the
 * kernel page table, proves that its tp register and stack work, reports itself
 * online and then waits for smp_release. Prints what it found. */
void smp_start(void);

/* Let the secondary harts in: from now on every online hart runs the scheduler and
 * takes jobs. Call from the boot hart, holding the kernel lock, once the boot-time
 * tests (which expect to run alone) are done and before the first real job. */
void smp_release(void);

/* Harts running kernel code, the boot hart included. */
unsigned smp_online_count(void);

#endif /* SMP_H */
