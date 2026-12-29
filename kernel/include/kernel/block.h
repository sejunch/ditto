/*
 * block.h: disks and their partitions.
 *
 * A driver fills in a blkdev for each disk (name, size, ops) and calls
 * blk_register_disk().  The disk's partition table (MBR or GPT) is read
 * and each partition becomes a blkdev of its own; every one of them
 * gets a node in /dev (vda, vda1, ...) and a line in /proc/partitions.
 *
 * Sectors are 512 bytes everywhere in this interface.
 */
#ifndef KERNEL_BLOCK_H
#define KERNEL_BLOCK_H

#include <kernel/deck.h>
#include <kernel/types.h>
#include <kernel/wait.h>

#define SECTOR_SIZE 512
#define BLOCK_MAJOR 254             /* our disks: minor = disk * 16 + partition */

struct blkdev;

struct blkdev_ops {
    /* Read or write count sectors at sector (relative to the disk). */
    int (*rw)(struct blkdev *disk, uint64_t sector, uint32_t count, void *buf, bool write);
    /* Make everything written so far durable (write cache flush). */
    int (*flush)(struct blkdev *disk);
};

struct blkdev {
    char name[16];                  /* "vda", "vda1" */
    uint64_t dev;                   /* MKDEV(BLOCK_MAJOR, minor) */
    uint64_t start;                 /* first sector on the disk (0 for a disk) */
    uint64_t nsectors;
    struct blkdev *disk;            /* the whole disk (itself for a disk) */
    const struct blkdev_ops *ops;   /* disks only */
    void *priv;
    bool readonly;
    int partno;                     /* 0 for the disk */
    /* disks only, for /proc/ditto/disks: what the drive calls itself, how it
       is attached ("nvme", "sata", "usb", "virtio"), its logical block size */
    char model[48];
    const char *transport;
    uint32_t block_size;            /* 0: 512 */
    bool gone;                      /* a partition the table no longer has (BLKRRPART) */
    uint64_t reads, writes;         /* sectors, for /proc/diskstats */
    struct deck_node node;
};

/* Fills in dev, disk, start; reads the partition table; makes /dev nodes. */
int blk_register_disk(struct blkdev *disk);
struct blkdev *blk_by_dev(uint64_t dev);
struct blkdev *blk_by_name(const char *name);       /* "vda1" or "/dev/vda1" */

/* Bounds-checked I/O relative to the start of bd (a disk or a partition). */
int blk_rw(struct blkdev *bd, uint64_t sector, uint32_t count, void *buf, bool write);
int blk_flush(struct blkdev *bd);

/* The next SCSI-style disk name: sda, sdb, ... (SATA and USB disks share them). */
void blk_sd_name(char *out, size_t size);

/* file_ops for /dev/vd* nodes */
const struct file_ops *blkdev_fops(uint64_t rdev);

struct sbuf;
void blk_describe_partitions(struct sbuf *s);       /* /proc/partitions */
void blk_describe_disks(struct sbuf *s);            /* /proc/ditto/disks */
/* Read the disk's partition table again (BLKRRPART); -EBUSY when a
   partition whose place changes is mounted or open. */
int blk_rescan(struct blkdev *disk);

/* drivers */
void virtio_blk_init(void);
void ahci_init(void);
void nvme_init(void);

#endif
