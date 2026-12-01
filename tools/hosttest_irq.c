/* Host-side tests of the receive queue (src/rxring.c) and of the interrupt
 * dispatch (src/irq.c), with a pretend PLIC and UART and the real job table. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "irq.h"
#include "job.h"
#include "jobtab.h"
#include "plic.h"
#include "rxring.h"
#include "uart.h"

#define TEST_UART_SRC 10

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define EQ(a, b) do { long long x_ = (long long)(a), y_ = (long long)(b); \
    if (x_ != y_) { printf("FAIL line %d: %s is %lld, wanted %lld\n", __LINE__, #a, x_, y_); failures++; } } while (0)

/* ---- pretend PLIC and UART ---- */

static uint32_t claims[16];       /* what plic_claim returns, in order; 0 ends */
static unsigned claim_pos, claim_calls;
static uint32_t completed[16];
static unsigned completed_count;
static int isr_calls;
static int isr_bytes;             /* what the next uart_rx_isr "receives" */
static int tx_calls, tx_bytes;    /* uart_tx_isr calls, and what it "sends" */
static int endless;               /* plic_claim never runs dry */

uint32_t plic_claim(void)
{
    claim_calls++;
    if (endless) {
        return TEST_UART_SRC;
    }
    return claim_pos < 16 ? claims[claim_pos++] : 0;
}

void plic_complete(uint32_t s)
{
    if (completed_count < 16) {
        completed[completed_count++] = s;
    }
}

int uart_rx_isr(void)
{
    isr_calls++;
    return isr_bytes;
}

uint32_t uart_irq_source(void)
{
    return TEST_UART_SRC;
}

int uart_tx_isr(void)
{
    tx_calls++;
    return tx_bytes;
}

static void reset(void)
{
    tx_calls = tx_bytes = 0;
    memset(claims, 0, sizeof claims);
    claim_pos = claim_calls = 0;
    completed_count = 0;
    isr_calls = 0;
    isr_bytes = 0;
    endless = 0;
    memset(job_table, 0, sizeof job_table);
}

static void test_ring(void)
{
    rx_clear();
    EQ(rx_count(), 0);
    EQ(rx_pop(), -1);

    CHECK(rx_push('a') == 0 && rx_push('b') == 0);
    EQ(rx_count(), 2);
    EQ(rx_pop(), 'a');
    EQ(rx_pop(), 'b');
    EQ(rx_pop(), -1);

    /* fill it: the next byte is dropped, and the contents are intact */
    for (int i = 0; i < RX_RING_SIZE; i++) {
        EQ(rx_push((uint8_t)i), 0);
    }
    EQ(rx_count(), RX_RING_SIZE);
    EQ(rx_push(0xee), -1);
    EQ(rx_count(), RX_RING_SIZE);
    for (int i = 0; i < RX_RING_SIZE; i++) {
        EQ(rx_pop(), i);
    }
    EQ(rx_pop(), -1);

    /* a byte value of 0xff is data, not "empty" */
    rx_push(0xff);
    EQ(rx_pop(), 0xff);

    /* wrap round many times, with the queue partly full */
    unsigned next_in = 0, next_out = 0;

    for (int round = 0; round < 5000; round++) {
        int pushes = 1 + round % 7;

        for (int i = 0; i < pushes; i++) {
            if (rx_push((uint8_t)next_in) == 0) {
                next_in++;
            }
        }
        int pops = 1 + (round * 3) % 6;

        for (int i = 0; i < pops; i++) {
            int b = rx_pop();

            if (b >= 0) {
                if (b != (int)(uint8_t)next_out) {
                    printf("FAIL: wrap-round order broken at %u\n", next_out);
                    failures++;
                    return;
                }
                next_out++;
            }
        }
    }
    EQ(rx_count(), next_in - next_out);

    rx_clear();
    EQ(rx_count(), 0);
    EQ(rx_pop(), -1);
    rx_push('z');
    EQ(rx_pop(), 'z');
}

static struct job *waiter(uint32_t id)
{
    struct job *j = &job_table[id - 1];

    j->id = id;
    j->state = JOB_RUNNING;
    jobtab_block_console(j);
    return j;
}

static void test_dispatch(void)
{
    struct job *a, *b, *other;

    /* nothing pending: no handler, no completion, nobody woken */
    reset();
    a = waiter(1);
    irq_dispatch();
    EQ(claim_calls, 1);
    EQ(isr_calls, 0);
    EQ(completed_count, 0);
    CHECK(a->state == JOB_BLOCKED);

    /* a UART interrupt: handled, completed, and the waiters wake up */
    reset();
    a = waiter(1);
    b = waiter(2);
    other = &job_table[2];
    other->id = 3;
    other->state = JOB_BLOCKED;
    other->waiting_for = 1;                 /* waits for a child: must stay asleep */
    claims[0] = TEST_UART_SRC;
    isr_bytes = 3;
    irq_dispatch();
    EQ(isr_calls, 1);
    EQ(completed_count, 1);
    EQ(completed[0], TEST_UART_SRC);
    CHECK(a->state == JOB_RUNNABLE && b->state == JOB_RUNNABLE);
    CHECK(other->state == JOB_BLOCKED);
    EQ(claim_calls, 2);                     /* it asked again, and got 0 */

    /* an interrupt with no byte (the UART had nothing): no wake-up */
    reset();
    a = waiter(1);
    claims[0] = TEST_UART_SRC;
    isr_bytes = 0;
    irq_dispatch();
    EQ(isr_calls, 1);
    EQ(completed_count, 1);
    CHECK(a->state == JOB_BLOCKED);

    /* a UART interrupt that only freed room in the output queue wakes the
     * waiters too: a writer may be waiting for it */
    reset();
    a = waiter(1);
    claims[0] = TEST_UART_SRC;
    isr_bytes = 0;
    tx_bytes = 5;
    irq_dispatch();
    EQ(tx_calls, 1);
    CHECK(a->state == JOB_RUNNABLE);

    /* an unknown source is completed, never handled */
    reset();
    a = waiter(1);
    claims[0] = 7;
    isr_bytes = 5;
    irq_dispatch();
    EQ(isr_calls, 0);
    EQ(tx_calls, 0);
    EQ(completed_count, 1);
    EQ(completed[0], 7);
    CHECK(a->state == JOB_BLOCKED);

    /* several in a row, in one call */
    reset();
    a = waiter(1);
    claims[0] = 7;
    claims[1] = TEST_UART_SRC;
    claims[2] = TEST_UART_SRC;
    isr_bytes = 1;
    irq_dispatch();
    EQ(isr_calls, 2);
    EQ(completed_count, 3);
    EQ(claim_calls, 4);
    CHECK(a->state == JOB_RUNNABLE);

    /* a PLIC that never stops claiming does not hang the kernel: it stops
     * after 64 claims, and has still completed every one it took */
    reset();
    endless = 1;
    irq_dispatch();
    EQ(claim_calls, 64);
    EQ(isr_calls, 64);
}

int main(void)
{
    test_ring();
    test_dispatch();

    if (failures == 0) {
        printf("interrupt host test: all checks passed\n");
        return 0;
    }
    printf("interrupt host test: %d failure(s)\n", failures);
    return 1;
}
