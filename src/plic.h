#ifndef PLIC_H
#define PLIC_H

#include <stdint.h>

/* Driver for the platform-level interrupt controller (PLIC) on QEMU's virt
 * machine, which routes device interrupts (here, the UART) to the hart.
 *
 * The defaults are those of the virt machine: the PLIC at 0x0c000000 and, for
 * hart h, context 2h for machine mode and 2h+1 for supervisor mode, which is
 * the one used here. plic_configure replaces them with what the device tree
 * says. */

/* Use the PLIC at this address, and this context for the hart (-1: the virt
 * default, 2h+1). Call before plic_init. */
void plic_configure(uint64_t base, int64_t context);

/* Prepare the PLIC for supervisor-mode interrupts on this hart: accept every
 * priority, and enable no source yet. */
void plic_init(uint64_t hartid);

/* Allow source (1 to 1023) to interrupt this hart, with priority 1. */
void plic_enable(uint32_t source);

/* The source of the highest-priority pending interrupt, which is then marked
 * as being handled; 0 if there is none. */
uint32_t plic_claim(void);

/* Tell the PLIC that the interrupt from source has been dealt with. */
void plic_complete(uint32_t source);

#endif /* PLIC_H */
