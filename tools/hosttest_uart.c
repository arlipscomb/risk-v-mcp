/* Host-side test of the UART driver (src/uart.c) against a model of a 16550:
 * a 16-byte transmit FIFO that loses bytes written to it when full (counted as
 * overruns), a transmitter that the test lets run, and a receive queue. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rxring.h"
#include "uart.h"

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define EQ(a, b) do { long long x_ = (long long)(a), y_ = (long long)(b); \
    if (x_ != y_) { printf("FAIL line %d: %s is %lld, wanted %lld\n", __LINE__, #a, x_, y_); failures++; } } while (0)

/* ---- the model ---- */

static uint8_t fifo[64];
static unsigned fifo_n;              /* bytes waiting in the transmit FIFO */
static uint8_t wire[1 << 16];        /* what the transmitter has sent */
static size_t wire_n;
static unsigned overruns;
static uint8_t ier, mcr, fcr;
static uint8_t rx_in[64];
static unsigned rx_in_n, rx_in_pos;
static int polls_before_empty;       /* a polled wait: the transmitter runs this often */
static unsigned long spins;
static int reenter;                  /* an interrupt arrives while the driver polls */

/* The transmitter sends k bytes. */
static void hw_transmit(unsigned k)
{
    while (k-- > 0 && fifo_n > 0) {
        wire[wire_n++] = fifo[0];
        memmove(fifo, fifo + 1, --fifo_n);
    }
}

static unsigned fifo_depth(void) { return (fcr & 1) ? 16 : 1; }

uint8_t uart_hw_read(unsigned reg)
{
    switch (reg) {
    case 0: /* RBR */
        return rx_in_pos < rx_in_n ? rx_in[rx_in_pos++] : 0;
    case 1:
        return ier;
    case 4:
        return mcr;
    case 5: { /* LSR */
        uint8_t v = 0;

        if (fifo_n == 0) {
            v |= 0x20;
        } else if (++spins % 3 == 0) {
            hw_transmit(1); /* time passes while the driver polls */
        }
        if (reenter && fifo_n == 0 && (ier & 2) != 0) {
            int saved = reenter;

            reenter = 0;
            uart_tx_isr(); /* the interrupt line is high: the handler runs now */
            reenter = saved;
        }
        if (rx_in_pos < rx_in_n) {
            v |= 0x01;
        }
        return v;
    }
    default:
        return 0;
    }
}

void uart_hw_write(unsigned reg, uint8_t v)
{
    switch (reg) {
    case 0: /* THR */
        if (fifo_n >= fifo_depth()) {
            overruns++;
        } else {
            fifo[fifo_n++] = v;
        }
        if (reenter) { /* an interrupt right after the store, before the driver moves on */
            int saved = reenter;

            reenter = 0;
            hw_transmit(16); /* the transmitter empties, so the interrupt is due */
            uart_tx_isr();
            reenter = saved;
        }
        break;
    case 1:
        ier = v;
        break;
    case 2:
        fcr = v & 1;
        if (v & 0x06) {
            fifo_n = 0;
        }
        break;
    case 4:
        mcr = v;
        break;
    default:
        break;
    }
}

/* The interrupt line: asserted when the transmit interrupt is enabled and the
 * transmitter is empty. */
static int tx_irq_pending(void) { return (ier & 2) != 0 && fifo_n == 0; }

static void reset(void)
{
    fifo_n = 0;
    wire_n = 0;
    overruns = 0;
    ier = mcr = 0;
    fcr = 1; /* the driver turns the FIFO on at start-up (uart_rx_init) */
    rx_in_n = rx_in_pos = 0;
    spins = 0;
    polls_before_empty = 0;
    uart_flush();
    wire_n = 0;
    overruns = 0;
    rx_clear();
}

static void expect_wire(const char *what, const char *want, size_t n)
{
    if (wire_n != n || memcmp(wire, want, n) != 0) {
        printf("FAIL %s: sent %zu bytes, wanted %zu (or different bytes)\n", what, wire_n, n);
        failures++;
    }
}

static void test_basic(void)
{
    reset();
    uart_rx_init();
    CHECK((fcr & 1) != 0);                 /* the FIFO is on */
    CHECK((ier & 1) != 0);                 /* the receive interrupt is on */
    CHECK((mcr & 8) != 0);
    CHECK((ier & 2) == 0);                 /* nothing to send: no transmit interrupt */

    EQ(uart_tx_space(), UART_TX_RING_SIZE);
    EQ(uart_tx_put('a'), 0);
    EQ(uart_tx_space(), UART_TX_RING_SIZE - 1);
    CHECK((ier & 2) != 0);                 /* queued: the interrupt will come */
    CHECK((ier & 1) != 0);                 /* and the receive one is untouched */
    CHECK(tx_irq_pending());

    EQ(uart_tx_isr(), 1);
    EQ(uart_tx_space(), UART_TX_RING_SIZE);
    CHECK((ier & 2) == 0);                 /* queue empty: interrupt off again */
    CHECK((ier & 1) != 0);
    hw_transmit(100);
    expect_wire("one byte", "a", 1);

    /* more than a FIFO's worth: 16 per interrupt, the rest stays queued */
    for (int i = 0; i < 40; i++) {
        uart_tx_put((uint8_t)('A' + i % 26));
    }
    EQ(uart_tx_isr(), 16);
    EQ(uart_tx_space(), UART_TX_RING_SIZE - 24);
    CHECK((ier & 2) != 0);
    EQ(uart_tx_isr(), 0);                  /* the FIFO is not empty yet: nothing moves */
    hw_transmit(100);
    EQ(uart_tx_isr(), 16);
    hw_transmit(100);
    EQ(uart_tx_isr(), 8);
    CHECK((ier & 2) == 0);
    hw_transmit(100);
    EQ(overruns, 0);
    CHECK(wire_n == 41);
    for (int i = 0; i < 40; i++) {
        EQ(wire[1 + i], 'A' + i % 26);
    }

    /* an interrupt with nothing queued is harmless */
    EQ(uart_tx_isr(), 0);
    CHECK((ier & 2) == 0);
}

static void test_full_queue(void)
{
    reset();
    for (unsigned i = 0; i < UART_TX_RING_SIZE; i++) {
        EQ(uart_tx_put((uint8_t)i), 0);
    }
    EQ(uart_tx_space(), 0);
    EQ(uart_tx_put(0xee), -1);              /* refused, nothing lost or overwritten */
    EQ(uart_tx_space(), 0);
    /* drain it through interrupts */
    unsigned guard = 0;

    while (uart_tx_space() < UART_TX_RING_SIZE && guard++ < 100000) {
        if (tx_irq_pending()) {
            uart_tx_isr();
        }
        hw_transmit(5);
    }
    hw_transmit(100);
    EQ(wire_n, UART_TX_RING_SIZE);
    for (unsigned i = 0; i < UART_TX_RING_SIZE && i < wire_n; i++) {
        if (wire[i] != (uint8_t)i) {
            printf("FAIL: byte %u wrong\n", i);
            failures++;
            break;
        }
    }
    EQ(overruns, 0);
}

static void test_order_with_polled(void)
{
    reset();
    /* queued bytes, then a polled one: the polled byte comes after */
    uart_tx_put('1');
    uart_tx_put('2');
    uart_tx_put('3');
    uart_putc('X');
    uart_flush();
    hw_transmit(100);
    expect_wire("polled after queued", "123X", 4);
    EQ(overruns, 0);
    EQ(uart_tx_space(), UART_TX_RING_SIZE);

    /* the transmit interrupt that is still enabled finds nothing and turns itself off */
    CHECK((ier & 2) != 0);
    EQ(uart_tx_isr(), 0);
    CHECK((ier & 2) == 0);

    /* polled output on its own */
    reset();
    for (int i = 0; i < 100; i++) {
        uart_putc((char)('a' + i % 26));
    }
    uart_flush();
    hw_transmit(100);
    EQ(wire_n, 100);
    EQ(overruns, 0);

    /* polled output never depends on the FIFO: with it off (one byte deep) it still works */
    reset();
    fcr = 0;
    for (int i = 0; i < 50; i++) {
        uart_putc((char)('A' + i % 26));
    }
    uart_flush();
    hw_transmit(100);
    EQ(wire_n, 50);
    EQ(overruns, 0);
    fcr = 1;

    /* flush with a long queue */
    reset();
    for (int i = 0; i < 1000; i++) {
        uart_tx_put((uint8_t)i);
    }
    uart_flush();
    hw_transmit(100);
    EQ(wire_n, 1000);
    EQ(overruns, 0);
}

/* Interrupts that arrive while the kernel is sending by polling must not take
 * bytes out of the queue underneath it: nothing doubled, nothing lost. */
static void test_interrupt_during_polling(void)
{
    reset();
    for (int i = 0; i < 300; i++) {
        uart_tx_put((uint8_t)('a' + i % 26));
    }
    reenter = 1;
    uart_putc('!');
    uart_flush();
    reenter = 0;
    hw_transmit(100);
    EQ(overruns, 0);
    EQ(wire_n, 301);
    for (int i = 0; i < 300 && (size_t)i < wire_n; i++) {
        if (wire[i] != (uint8_t)('a' + i % 26)) {
            printf("FAIL: byte %d doubled or out of order\n", i);
            failures++;
            break;
        }
    }
    CHECK(wire[300] == '!');
    EQ(uart_tx_space(), UART_TX_RING_SIZE);

    /* and the ordinary interrupt still works afterwards */
    reset();
    uart_tx_put('q');
    EQ(uart_tx_isr(), 1);
}

static void test_receive(void)
{
    reset();
    uart_rx_init();
    rx_in_n = 3;
    memcpy(rx_in, "abc", 3);
    EQ(uart_rx_isr(), 3);
    EQ(uart_getc(), 'a');
    EQ(uart_getc(), 'b');
    EQ(uart_getc(), 'c');
    EQ(uart_getc(), -1);
    EQ(uart_rx_isr(), 0);

    /* typed while output is queued: both go the right way */
    reset();
    uart_rx_init();
    uart_tx_put('o');
    rx_in_n = 1;
    rx_in_pos = 0;
    rx_in[0] = 'k';
    EQ(uart_rx_isr(), 1);
    EQ(uart_tx_isr(), 1);
    hw_transmit(10);
    EQ(uart_getc(), 'k');
    expect_wire("both ways", "o", 1);
}

/* Random mixes of queueing, polled output, interrupts and time. Whatever
 * happens, the wire gets exactly the bytes in order, and the FIFO never
 * overruns. */
static void test_random(void)
{
    uint64_t rng = 12345;
    static uint8_t expect[1 << 16];
    size_t en = 0;

    reset();
    for (int step = 0; step < 200000; step++) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        unsigned op = (unsigned)(rng >> 33) % 10;
        uint8_t b = (uint8_t)(rng >> 20);

        if (en > sizeof expect - 4) {
            break;
        }
        switch (op) {
        case 0: case 1: case 2: case 3:
            if (uart_tx_put(b) == 0) {
                expect[en++] = b;
            }
            break;
        case 4:
            if (op == 4 && (rng >> 50) % 40 == 0) { /* a polled byte now and then */
                uart_putc((char)b);
                expect[en++] = b;
            }
            break;
        case 5: case 6:
            if (tx_irq_pending()) {
                uart_tx_isr();
            }
            break;
        default:
            hw_transmit((unsigned)(rng >> 40) % 9);
            break;
        }
    }
    uart_flush();
    hw_transmit(100);
    EQ(overruns, 0);
    EQ(wire_n, en);
    CHECK(wire_n == en && memcmp(wire, expect, en) == 0);
}

static void test_configure(void)
{
    EQ(uart_base(), 0x10000000);
    EQ(uart_irq_source(), 10);
    uart_configure(0x20000000, 33);
    EQ(uart_base(), 0x20000000);
    EQ(uart_irq_source(), 33);
    uart_configure(0x10000000, 10);
}

int main(void)
{
    test_basic();
    test_full_queue();
    test_order_with_polled();
    test_interrupt_during_polling();
    test_receive();
    test_random();
    test_configure();
    if (failures == 0) {
        printf("uart host test: all checks passed\n");
        return 0;
    }
    printf("uart host test: %d failure(s)\n", failures);
    return 1;
}
