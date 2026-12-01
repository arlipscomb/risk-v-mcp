#ifndef BLK_H
#define BLK_H

#include <stdint.h>

#define BLK_SECTOR_SIZE 512U

/* Most sectors one request can carry (one 4 KiB page). */
#define BLK_MAX_SECTORS 8U

/* Find and set up the first virtio-blk device the device tree lists.
 * Returns 0, or -1 if there is none or it could not be initialised. */
int blk_init(void);

uint64_t blk_sector_count(void);
int blk_read_only(void);

/* Read or write count sectors (1 to BLK_MAX_SECTORS) starting at sector.
 * buf must be kernel memory (identity-mapped, so physically contiguous) with
 * room for count * BLK_SECTOR_SIZE bytes. I/O is polled: the call returns
 * when the device has finished. Returns 0, or -1 on error. */
int blk_read(uint64_t sector, void *buf, uint32_t count);
int blk_write(uint64_t sector, const void *buf, uint32_t count);

#endif /* BLK_H */
