#ifndef CONIN_H
#define CONIN_H

#include <stddef.h>
#include <stdint.h>

#include "lined.h"

struct job;

/* Longest line the console accepts, counting the final '\n'. */
#define CONIN_LINE_MAX LINED_MAX

/* Read from the console for job j, one line at a time (cooked mode).
 *
 * Waits until a whole line has been typed: the job is blocked, not polling,
 * and the receive interrupt wakes it (see irq.h). While
 * it waits the kernel echoes what is typed, in the job's colour, and edits the
 * line as lined.h describes (cursor keys, Backspace, Delete, Ctrl-K/U/W/Y, a
 * history of earlier lines, Ctrl-C to cancel the line, ...). Ctrl-D on an empty
 * line ends the input: the read returns 0. A line holds at most
 * CONIN_LINE_MAX - 1 characters; further characters are dropped.
 *
 * Returns the number of bytes put in buf (at most n; if the line is longer,
 * the rest is returned by the next call, to whichever job reads next), or 0
 * for end of file. n must not be 0.
 *
 * There is one console: if one job is part-way through typing a line, another
 * job's read waits until that line is done. Input typed while no job is
 * reading is kept (up to RX_RING_SIZE bytes) and appears when a job next reads;
 * it is not echoed until then. */
int64_t conin_read(struct job *j, uint8_t *buf, size_t n);

#endif /* CONIN_H */
