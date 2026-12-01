/* Polled virtio-blk driver over virtio-mmio (modern, version 2).
 *
 * One virtqueue with one request in flight at a time. A request is a chain of
 * three descriptors: a header (type and sector, read by the device), the data
 * buffer, and a one-byte status the device writes last. The kernel is
 * identity-mapped, so the addresses of its buffers are also their physical
 * addresses, which is what the device needs.
 *
 * Completion is detected by polling the used ring, so no interrupt setup is
 * needed yet.
 */

#include <stddef.h>
#include <stdint.h>

#include "blk.h"
#include "console.h"
#include "csr.h"
#include "dt.h"
#include "pmm.h"
#include "uart.h"
#include "virtio.h"

#define QUEUE_SIZE   8 /* descriptors; must be a power of two */
#define AVAIL_OFFSET (QUEUE_SIZE * 16)
#define USED_OFFSET  256

#define VIRTIO_BLK_T_IN  0U /* read */
#define VIRTIO_BLK_T_OUT 1U /* write */
#define VIRTIO_BLK_F_RO  (1U << 5)

struct blk_req_header {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
};

static uint64_t mmio_base;
static int ready;
static int read_only;
static uint64_t capacity; /* in 512-byte sectors */

static struct virtq_desc *desc;
static struct virtq_avail *avail;
static volatile struct virtq_used *used;
static uint16_t avail_idx;
static uint16_t last_used_idx;

static struct blk_req_header req_header __attribute__((aligned(16)));
static volatile uint8_t req_status;

static uint32_t reg_read(uint32_t offset)
{
    return *(volatile uint32_t *)(uintptr_t)(mmio_base + offset);
}

static void reg_write(uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(uintptr_t)(mmio_base + offset) = value;
}

static void fence(void)
{
    __asm__ volatile("fence iorw, iorw" ::: "memory");
}

static void fail_device(void)
{
    reg_write(VIRTIO_MMIO_STATUS, VIRTIO_STATUS_FAILED);
}

/* Run the initialisation sequence from the virtio spec for the device at
 * mmio_base. Returns 0, or -1 after marking the device failed. */
static int setup_device(void)
{
    uint32_t status = 0;

    /* Reset, then wait for the device to report that it is done. */
    reg_write(VIRTIO_MMIO_STATUS, 0);
    for (int i = 0; i < 1000000 && reg_read(VIRTIO_MMIO_STATUS) != 0; i++) {
    }

    status |= VIRTIO_STATUS_ACKNOWLEDGE;
    reg_write(VIRTIO_MMIO_STATUS, status);
    status |= VIRTIO_STATUS_DRIVER;
    reg_write(VIRTIO_MMIO_STATUS, status);

    /* Features: VERSION_1 is required, and the read-only bit is the only
     * block feature this driver understands. */
    reg_write(VIRTIO_MMIO_DEVICE_FEATURES_SEL, 0);
    uint32_t features_low = reg_read(VIRTIO_MMIO_DEVICE_FEATURES);
    reg_write(VIRTIO_MMIO_DEVICE_FEATURES_SEL, 1);
    uint32_t features_high = reg_read(VIRTIO_MMIO_DEVICE_FEATURES);

    if ((features_high & VIRTIO_F_VERSION_1_WORD1) == 0) {
        fail_device();
        return -1;
    }
    read_only = (features_low & VIRTIO_BLK_F_RO) != 0;

    reg_write(VIRTIO_MMIO_DRIVER_FEATURES_SEL, 0);
    reg_write(VIRTIO_MMIO_DRIVER_FEATURES, features_low & VIRTIO_BLK_F_RO);
    reg_write(VIRTIO_MMIO_DRIVER_FEATURES_SEL, 1);
    reg_write(VIRTIO_MMIO_DRIVER_FEATURES, VIRTIO_F_VERSION_1_WORD1);

    status |= VIRTIO_STATUS_FEATURES_OK;
    reg_write(VIRTIO_MMIO_STATUS, status);
    if ((reg_read(VIRTIO_MMIO_STATUS) & VIRTIO_STATUS_FEATURES_OK) == 0) {
        fail_device();
        return -1;
    }

    /* Queue 0: descriptors, available ring and used ring share one page. */
    reg_write(VIRTIO_MMIO_QUEUE_SEL, 0);
    if (reg_read(VIRTIO_MMIO_QUEUE_READY) != 0 ||
        reg_read(VIRTIO_MMIO_QUEUE_NUM_MAX) < QUEUE_SIZE) {
        fail_device();
        return -1;
    }

    uint8_t *page = pmm_alloc(); /* zeroed */
    if (page == NULL) {
        fail_device();
        return -1;
    }
    desc = (struct virtq_desc *)page;
    avail = (struct virtq_avail *)(page + AVAIL_OFFSET);
    used = (volatile struct virtq_used *)(page + USED_OFFSET);
    avail_idx = 0;
    last_used_idx = 0;

    uint64_t desc_addr = (uint64_t)(uintptr_t)desc;
    uint64_t avail_addr = (uint64_t)(uintptr_t)avail;
    uint64_t used_addr = (uint64_t)(uintptr_t)used;

    reg_write(VIRTIO_MMIO_QUEUE_NUM, QUEUE_SIZE);
    reg_write(VIRTIO_MMIO_QUEUE_DESC_LOW, (uint32_t)desc_addr);
    reg_write(VIRTIO_MMIO_QUEUE_DESC_HIGH, (uint32_t)(desc_addr >> 32));
    reg_write(VIRTIO_MMIO_QUEUE_DRIVER_LOW, (uint32_t)avail_addr);
    reg_write(VIRTIO_MMIO_QUEUE_DRIVER_HIGH, (uint32_t)(avail_addr >> 32));
    reg_write(VIRTIO_MMIO_QUEUE_DEVICE_LOW, (uint32_t)used_addr);
    reg_write(VIRTIO_MMIO_QUEUE_DEVICE_HIGH, (uint32_t)(used_addr >> 32));
    reg_write(VIRTIO_MMIO_QUEUE_READY, 1);

    status |= VIRTIO_STATUS_DRIVER_OK;
    reg_write(VIRTIO_MMIO_STATUS, status);

    capacity = (uint64_t)reg_read(VIRTIO_MMIO_CONFIG) |
               ((uint64_t)reg_read(VIRTIO_MMIO_CONFIG + 4) << 32);
    return 0;
}

int blk_init(void)
{
    for (unsigned n = 0;; n++) {
        const struct dt_device *dev = dt_find_compatible("virtio,mmio", n);

        if (dev == NULL) {
            return -1;
        }

        /* Empty slots still answer with the magic value but device ID 0. */
        mmio_base = dev->base;
        if (reg_read(VIRTIO_MMIO_MAGIC_VALUE) != VIRTIO_MMIO_MAGIC ||
            reg_read(VIRTIO_MMIO_DEVICE_ID) != VIRTIO_ID_BLOCK) {
            continue;
        }

        uint32_t version = reg_read(VIRTIO_MMIO_VERSION);
        if (version != 2) {
            con_warn("virtio-blk at 0x%lx is transport version %u; need 2 "
                     "(run QEMU with -global virtio-mmio.force-legacy=false)",
                     dev->base, version);
            continue;
        }

        if (setup_device() == 0) {
            ready = 1;
            return 0;
        }
    }
}

uint64_t blk_sector_count(void)
{
    return capacity;
}

int blk_read_only(void)
{
    return read_only;
}

/* Submit one request and wait for it. Returns 0 on success, -1 if the device
 * reported an error, -2 on timeout (the device is then no longer used). */
static int request(uint32_t type, uint64_t sector, void *buf, uint32_t bytes)
{
    req_header.type = type;
    req_header.reserved = 0;
    req_header.sector = sector;
    req_status = 0xff; /* the device overwrites this with 0 on success */

    desc[0].addr = (uint64_t)(uintptr_t)&req_header;
    desc[0].len = sizeof req_header;
    desc[0].flags = VIRTQ_DESC_F_NEXT;
    desc[0].next = 1;

    desc[1].addr = (uint64_t)(uintptr_t)buf;
    desc[1].len = bytes;
    desc[1].flags = VIRTQ_DESC_F_NEXT |
                    (type == VIRTIO_BLK_T_IN ? VIRTQ_DESC_F_WRITE : 0);
    desc[1].next = 2;

    desc[2].addr = (uint64_t)(uintptr_t)&req_status;
    desc[2].len = 1;
    desc[2].flags = VIRTQ_DESC_F_WRITE;
    desc[2].next = 0;

    /* Publish the chain: ring entry first, then the index that exposes it. */
    avail->ring[avail_idx % QUEUE_SIZE] = 0; /* head descriptor */
    fence();
    avail_idx++;
    avail->idx = avail_idx;
    fence();
    reg_write(VIRTIO_MMIO_QUEUE_NOTIFY, 0);

    uint64_t start = csr_read(0xc01); /* time */
    uint64_t timeout = dt_timebase_hz(); /* one second */
    while (used->idx == last_used_idx) {
        if (csr_read(0xc01) - start > timeout) {
            ready = 0; /* the device may still write to our buffers */
            return -2;
        }
    }
    fence();
    last_used_idx++;

    uint32_t pending = reg_read(VIRTIO_MMIO_INTERRUPT_STATUS);
    if (pending != 0) {
        reg_write(VIRTIO_MMIO_INTERRUPT_ACK, pending);
    }

    return req_status == 0 ? 0 : -1;
}

static int check_args(uint64_t sector, const void *buf, uint32_t count)
{
    if (!ready || buf == NULL || count == 0 || count > BLK_MAX_SECTORS) {
        return -1;
    }
    if (sector >= capacity || count > capacity - sector) {
        return -1;
    }
    return 0;
}

int blk_read(uint64_t sector, void *buf, uint32_t count)
{
    if (check_args(sector, buf, count) != 0) {
        return -1;
    }
    return request(VIRTIO_BLK_T_IN, sector, buf, count * BLK_SECTOR_SIZE) == 0
               ? 0
               : -1;
}

int blk_write(uint64_t sector, const void *buf, uint32_t count)
{
    if (read_only || check_args(sector, buf, count) != 0) {
        return -1;
    }
    return request(VIRTIO_BLK_T_OUT, sector, (void *)(uintptr_t)buf,
                   count * BLK_SECTOR_SIZE) == 0
               ? 0
               : -1;
}
