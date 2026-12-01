/* Line-at-a-time console input. See conin.h. */

#include <stddef.h>
#include <stdint.h>

#include "conin.h"
#include "job.h"
#include "jobtab.h"
#include "lined.h"
#include "sysfile.h"
#include "uart.h"

static struct lined ed;      /* the line being typed, and the history */
static size_t line_pos;      /* bytes already handed out, once complete */
static int complete;         /* the line ends in '\n' and is being handed out */
static uint32_t owner;       /* job part-way through typing a line, or 0 */
static int ed_ready;

/* What the editor wants the terminal to show goes out as the reading job's
 * own output. */
static void echo(void *ctx, const char *s, size_t n)
{
    console_write_job(ctx, (const uint8_t *)s, n);
}

static int64_t hand_out(uint8_t *buf, size_t n)
{
    size_t left = ed.len - line_pos;
    size_t take = left < n ? left : n;

    for (size_t i = 0; i < take; i++) {
        buf[i] = ed.buf[line_pos + i];
    }
    line_pos += take;
    if (line_pos == ed.len) {
        lined_reset(&ed);
        line_pos = 0;
        complete = 0;
    }
    return (int64_t)take;
}

int64_t conin_read(struct job *j, uint8_t *buf, size_t n)
{
    if (n == 0) {
        return 0;
    }
    if (!ed_ready) {
        lined_init(&ed);
        ed_ready = 1;
    }
    for (;;) {
        if (complete) {
            return hand_out(buf, n);
        }
        if (owner != 0 && owner != j->id) {
            job_block_console(); /* someone else is typing a line */
            continue;
        }
        int c = uart_getc();
        if (c < 0) {
            job_block_console(); /* woken by the receive interrupt */
            continue;
        }
        owner = j->id;

        switch (lined_feed(&ed, (uint8_t)c, echo, j)) {
        case LINED_LINE:
            complete = 1;
            line_pos = 0;
            owner = 0;
            jobtab_wake_console(); /* other readers may now take over */
            break;
        case LINED_EOF:
            owner = 0;
            jobtab_wake_console();
            return 0;
        case LINED_CANCEL: /* the line is gone: whoever reads next starts afresh */
            owner = 0;
            jobtab_wake_console();
            break;
        case LINED_NONE:
            break;
        }
    }
}
