/* Device interrupt handling. See irq.h. */

#include <stdint.h>

#include "irq.h"
#include "jobtab.h"
#include "plic.h"
#include "uart.h"
#include "lockcheck.h"

/* More claims than this in one go means the PLIC is not behaving; stop and let
 * the next interrupt come round. */
#define MAX_CLAIMS 64

void irq_dispatch(void)
{
    LOCK_CHECK();
    int progress = 0;

    for (int i = 0; i < MAX_CLAIMS; i++) {
        uint32_t source = plic_claim();

        if (source == 0) {
            break;
        }
        if (source == uart_irq_source()) {
            progress += uart_rx_isr(); /* bytes typed: readers can go on */
            progress += uart_tx_isr(); /* room in the output queue: so can writers */
        }
        plic_complete(source);
    }
    if (progress > 0) {
        jobtab_wake_console();
    }
}
