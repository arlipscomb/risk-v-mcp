#ifndef PANIC_H
#define PANIC_H

/* Print a message and stop the machine: the hart that panics first tells the other
 * harts to stop (they park), waits a moment for them, prints, and halts. A hart that
 * panics while another already has stops silently. */
void panic(const char *msg) __attribute__((noreturn));

/* Has some hart panicked? The other harts check this to stop. */
int panic_in_progress(void);

/* The first half of panic(), for the kernel trap report as well: returns on the
 * hart that panicked first, after the others have been stopped (or a short wait
 * has run out); parks every other hart that calls it. Returns the number of other
 * harts that had not stopped when the wait ended. */
unsigned panic_begin(void);

#endif /* PANIC_H */
