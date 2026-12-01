/* Driver for the NS16550A UART: interrupt-driven receive and transmit through
 * two queues, and a polled path for the kernel's own messages. See uart.h. */

#include "rxring.h"
#include "uart.h"

#define UART0_BASE        0x10000000UL
#define UART0_IRQ         10
#define UART_THR          0x00 /* transmit holding register */
#define UART_LSR          0x05 /* line status register */
#define UART_RBR          0x00 /* receive buffer register (same offset as THR) */
#define UART_IER          0x01 /* interrupt enable register */
#define UART_IER_RX       0x01 /* interrupt when a byte is received */
#define UART_IER_TX       0x02 /* interrupt when the transmitter is empty */
#define UART_FCR          0x02 /* FIFO control register (write only) */
#define UART_FCR_ENABLE   0x01
#define UART_FCR_CLEAR    0x06 /* clear the receive and transmit FIFOs */
#define UART_FIFO_DEPTH   16
#define UART_MCR          0x04 /* modem control register */
#define UART_MCR_OUT2     0x08 /* needed for the interrupt line on real 16550s */
#define UART_MCR_LOOP     0x10 /* loopback */
#define UART_LSR_TX_EMPTY 0x20
#define UART_LSR_RX_READY 0x01

static uint64_t base = UART0_BASE;
static uint32_t irq_source = UART0_IRQ;

#ifndef HOST_TEST
#include "csr.h"
#endif

#ifdef HOST_TEST
/* The tests supply a model of the registers. */
uint8_t uart_hw_read(unsigned reg);
void uart_hw_write(unsigned reg, uint8_t value);
#define RD(reg)     uart_hw_read(reg)
#define WR(reg, v)  uart_hw_write((reg), (uint8_t)(v))
#else
#define RD(reg)     (*(volatile uint8_t *)(uintptr_t)(base + (reg)))
#define WR(reg, v)  (*(volatile uint8_t *)(uintptr_t)(base + (reg)) = (uint8_t)(v))
#endif

/* The transmit queue: a write into it never waits for the UART. */
_Static_assert((UART_TX_RING_SIZE & (UART_TX_RING_SIZE - 1)) == 0, "UART_TX_RING_SIZE must be a power of two");
static uint8_t tx_ring[UART_TX_RING_SIZE];
static unsigned tx_head; /* next byte to send */
static unsigned tx_tail; /* next free place; both count up and wrap via the mask */

/* The queue and the interrupt-enable register are shared between the code that
 * fills the queue and the interrupt handler, which can run (on this hart) at any
 * instruction when interrupts are on. Each of these functions therefore runs with
 * interrupts off and all its memory writes done before they are back on: the
 * compiler barriers matter because the CSR accesses alone do not order ordinary
 * stores, and a handler that ran between "byte queued" and "interrupt enabled" (or
 * saw only half of the update) would leave a byte in the queue with the transmit
 * interrupt off, and so never sent. */
#define COMPILER_BARRIER() __asm__ volatile("" ::: "memory")

#ifdef HOST_TEST
#define IRQ_OFF()      0UL
#define IRQ_RESTORE(s) ((void)(s))
#else
#define IRQ_OFF()                          \
    ({                                     \
        uint64_t s_ = csr_read(sstatus);   \
        csr_clear(sstatus, SSTATUS_SIE);   \
        COMPILER_BARRIER();                \
        s_ & SSTATUS_SIE;                  \
    })
#define IRQ_RESTORE(s)                     \
    do {                                   \
        COMPILER_BARRIER();                \
        if ((s) != 0) {                    \
            csr_set(sstatus, SSTATUS_SIE); \
        }                                  \
    } while (0)
#endif

void uart_configure(uint64_t address, uint32_t irq)
{
    base = address;
    irq_source = irq;
}

uint32_t uart_irq_source(void)
{
    return irq_source;
}

static void tx_irq(int on)
{
    uint8_t ier = RD(UART_IER);

    WR(UART_IER, on ? (ier | UART_IER_TX) : (ier & ~UART_IER_TX));
}

/* Set while the queue is being sent by polling. The kernel's own output can run
 * with interrupts on (the idle loop at the end of boot), and an interrupt
 * arriving part-way through must not also take bytes from the queue. */
static volatile int draining;

/* Send the queued bytes by polling, oldest first. */
static void tx_drain_polled(void)
{
    draining = 1;
    while (tx_head != tx_tail) {
        while ((RD(UART_LSR) & UART_LSR_TX_EMPTY) == 0) {
        }
        WR(UART_THR, tx_ring[tx_head % UART_TX_RING_SIZE]);
        tx_head++;
    }
    draining = 0;
}

void uart_putc(char c)
{
    tx_drain_polled(); /* whatever was queued comes out first */
    while ((RD(UART_LSR) & UART_LSR_TX_EMPTY) == 0) {
    }
    WR(UART_THR, (uint8_t)c);
}

void uart_flush(void)
{
    tx_drain_polled();
    while ((RD(UART_LSR) & UART_LSR_TX_EMPTY) == 0) {
    }
}

unsigned uart_tx_space(void)
{
    return UART_TX_RING_SIZE - (tx_tail - tx_head);
}

int uart_tx_put(uint8_t b)
{
    uint64_t s = IRQ_OFF();

    if (uart_tx_space() == 0) {
        IRQ_RESTORE(s);
        return -1;
    }
    tx_ring[tx_tail % UART_TX_RING_SIZE] = b;
    COMPILER_BARRIER(); /* the byte is in place before the tail moves ... */
    tx_tail++;
    COMPILER_BARRIER(); /* ... and the tail has moved before the interrupt is enabled */
    tx_irq(1); /* the interrupt fires when the transmitter is empty, which is soon */
    IRQ_RESTORE(s);
    return 0;
}

static int tx_isr_locked(void);

int uart_tx_isr(void)
{
    uint64_t s = IRQ_OFF(); /* also when called by hand, with interrupts on */
    int sent = tx_isr_locked();

    IRQ_RESTORE(s);
    return sent;
}

static int tx_isr_locked(void)
{
    int sent = 0;

    if (draining) {
        return 0; /* the polled path is emptying the queue right now */
    }
    if ((RD(UART_LSR) & UART_LSR_TX_EMPTY) != 0) {
        /* The FIFO is empty: it takes a full load. */
        while (tx_head != tx_tail && sent < UART_FIFO_DEPTH) {
            WR(UART_THR, tx_ring[tx_head % UART_TX_RING_SIZE]);
            tx_head++;
            sent++;
        }
    }
    if (tx_head == tx_tail) {
        tx_irq(0); /* nothing more to send: stop the interrupts until there is */
    }
    return sent;
}

int uart_getc(void)
{
    return rx_pop();
}

void uart_rx_init(void)
{
    /* The FIFOs may have been left off by the firmware; the transmit
     * interrupt code relies on a 16-byte one. */
    WR(UART_FCR, UART_FCR_ENABLE | UART_FCR_CLEAR);
    while ((RD(UART_LSR) & UART_LSR_RX_READY) != 0) {
        (void)RD(UART_RBR); /* anything typed before now is dropped */
    }
    WR(UART_MCR, RD(UART_MCR) | UART_MCR_OUT2);
    WR(UART_IER, RD(UART_IER) | UART_IER_RX);
}

int uart_rx_isr(void)
{
    uint64_t s = IRQ_OFF(); /* two handlers must not both be draining the FIFO */
    int n = 0;

    while ((RD(UART_LSR) & UART_LSR_RX_READY) != 0) {
        rx_push(RD(UART_RBR)); /* a full queue drops the byte */
        n++;
    }
    IRQ_RESTORE(s);
    return n;
}

void uart_debug_regs(uint8_t *ier, uint8_t *lsr, uint8_t *iir)
{
    *ier = RD(UART_IER);
    *lsr = RD(UART_LSR);
    *iir = RD(0x02); /* the identification register: same offset as FCR */
}

void uart_set_loopback(int on)
{
    uint8_t mcr = RD(UART_MCR);

    WR(UART_MCR, on ? (mcr | UART_MCR_LOOP) : (mcr & ~UART_MCR_LOOP));
}

void uart_puts(const char *s)
{
    while (*s != '\0') {
        if (*s == '\n') {
            uart_putc('\r');
        }
        uart_putc(*s++);
    }
}

void uart_puthex(uint64_t v)
{
    static const char digits[] = "0123456789abcdef";

    uart_puts("0x");
    for (int shift = 60; shift >= 0; shift -= 4) {
        uart_putc(digits[(v >> shift) & 0xf]);
    }
}

void uart_putdec(uint64_t v)
{
    char buf[20]; /* enough for 2^64 - 1 */
    int n = 0;

    do {
        buf[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v != 0);

    while (n > 0) {
        uart_putc(buf[--n]);
    }
}

uint64_t uart_base(void)
{
    return base;
}
