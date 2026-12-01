#ifndef SHLINE_H
#define SHLINE_H

/* Command-line helpers for the shell. Plain C with no system calls, so they
 * can be tested on the host. */

#define SH_NAME_MAX 47 /* the longest file name (FS_NAME_MAX) */

/* Split line, in place, into words separated by spaces, tabs, CR and LF.
 * Puts pointers to the words in words[] (room for max) and returns how many,
 * or -1 if there are more than max. */
int sh_split(char *line, char **words, int max);

/* Parse an unsigned number, in decimal or as 0x... hex. Returns 1 and sets
 * *out, or 0 if s is not a whole number or does not fit. */
int sh_number(const char *s, unsigned long *out);

/* The file names to try, in order, for a command typed as cmd.
 * A name with a '/' in it is used as typed. Otherwise the directories BIN/
 * and DEMO/ are searched, each with the name as typed and then in capitals.
 * out[i] receives NUL-terminated names; returns how many (0 if cmd is empty or
 * too long). */
int sh_candidates(const char *cmd, char out[][SH_NAME_MAX + 1], int max);

#endif /* SHLINE_H */
