/* Events. See event.h and syscall.h. */

#include <stddef.h>
#include <stdint.h>

#include "event.h"
#include "jobtab.h"
#include "syscall.h"
#include "lockcheck.h"

struct event {
    int used;
    int counting;
    int64_t value;   /* normal: 1 if happened; counting: the count */
    unsigned refs;   /* handles held by jobs */
    char name[SYS_EVENT_NAME_MAX + 1];
};

static struct event table[MAX_EVENTS];

#define COUNT_MAX 0x7fffffffLL

void ev_init_job(struct job *j)
{
    for (int i = 0; i < SYS_MAX_EVENTS; i++) {
        j->events[i] = 0;
    }
    j->wait_event = 0;
    j->wake_at = 0;
}

unsigned ev_in_use(void)
{
    unsigned n = 0;

    for (int i = 0; i < MAX_EVENTS; i++) {
        n += table[i].used != 0;
    }
    return n;
}

static int name_ok(const char *name, size_t *len)
{
    size_t n = 0;

    while (name[n] != '\0') {
        if ((unsigned char)name[n] < 0x20 || (unsigned char)name[n] == 0x7f) {
            return 0;
        }
        n++;
        if (n > SYS_EVENT_NAME_MAX) {
            return 0;
        }
    }
    *len = n;
    return n > 0;
}

static int same_name(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* The event under handle h of job j, or NULL. */
static struct event *lookup(struct job *j, uint64_t h, uint32_t *index)
{
    if (h >= SYS_MAX_EVENTS || j->events[h] == 0) {
        return NULL;
    }
    if (index != NULL) {
        *index = (uint32_t)(j->events[h] - 1);
    }
    return &table[j->events[h] - 1];
}

int64_t ev_open(struct job *j, const char *name, uint64_t flags)
{
    LOCK_CHECK();
    size_t len;
    int slot = -1;
    int found = -1;

    if ((flags & ~(uint64_t)(EVENT_CREATE | EVENT_COUNTING)) != 0 || !name_ok(name, &len)) {
        return E_INVAL;
    }
    int counting = (flags & EVENT_COUNTING) != 0;

    for (int i = 0; i < MAX_EVENTS; i++) {
        if (table[i].used && same_name(table[i].name, name)) {
            found = i;
            break;
        }
    }
    if (found >= 0 && table[found].counting != counting) {
        return E_INVAL;
    }
    if (found < 0 && (flags & EVENT_CREATE) == 0) {
        return E_NOENT;
    }
    for (int i = 0; i < SYS_MAX_EVENTS; i++) {
        if (j->events[i] == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return E_NOHANDLE;
    }
    if (found < 0) {
        for (int i = 0; i < MAX_EVENTS; i++) {
            if (!table[i].used) {
                found = i;
                break;
            }
        }
        if (found < 0) {
            return E_NOMEM;
        }
        struct event *e = &table[found];

        e->used = 1;
        e->counting = counting;
        e->value = 0;
        e->refs = 0;
        for (size_t i = 0; i <= len; i++) {
            e->name[i] = name[i];
        }
    }
    table[found].refs++;
    j->events[slot] = (uint8_t)(found + 1);
    return slot;
}

int64_t ev_close(struct job *j, uint64_t h)
{
    LOCK_CHECK();
    uint32_t idx;
    struct event *e = lookup(j, h, &idx);

    if (e == NULL) {
        return E_BADH;
    }
    j->events[h] = 0;
    if (--e->refs == 0) {
        e->used = 0;
    }
    return 0;
}

int64_t ev_cause(struct job *j, uint64_t h)
{
    LOCK_CHECK();
    uint32_t idx;
    struct event *e = lookup(j, h, &idx);

    if (e == NULL) {
        return E_BADH;
    }
    if (e->counting) {
        if (e->value < COUNT_MAX) {
            e->value++;
        }
    } else {
        e->value = 1;
    }
    /* Everyone waiting looks again; for a counting event the first to run takes
     * the count and the rest go back to waiting. */
    jobtab_wake_event(idx);
    return 0;
}

int64_t ev_reset(struct job *j, uint64_t h)
{
    LOCK_CHECK();
    struct event *e = lookup(j, h, NULL);

    if (e == NULL) {
        return E_BADH;
    }
    e->value = 0;
    return 0;
}

int64_t ev_probe(struct job *j, uint64_t h)
{
    LOCK_CHECK();
    struct event *e = lookup(j, h, NULL);

    if (e == NULL) {
        return E_BADH;
    }
    return e->value;
}

int ev_take(struct job *j, uint64_t h, uint32_t *index)
{
    LOCK_CHECK();
    struct event *e = lookup(j, h, index);

    if (e == NULL) {
        return E_BADH;
    }
    if (e->value == 0) {
        return 0;
    }
    if (e->counting) {
        e->value--;
    }
    return 1;
}

void ev_release_all(struct job *j)
{
    LOCK_CHECK();
    for (int i = 0; i < SYS_MAX_EVENTS; i++) {
        if (j->events[i] != 0) {
            (void)ev_close(j, (uint64_t)i);
        }
    }
}
