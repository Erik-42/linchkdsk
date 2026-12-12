/*
 * Volume operations: open/close, ntfs3 ioctls, libntfs-3g integration
 */

#include "linchkdsk.h"
#include "compat.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <mntent.h>
#include <errno.h>
#include <string.h>

/* ============================================================
 * Context creation/destruction
 * ============================================================ */
linchkdsk_ctx_t *linchkdsk_ctx_create(const char *device, chkdsk_level_t level)
{
    linchkdsk_ctx_t *ctx = xzalloc(sizeof(linchkdsk_ctx_t));
    ctx->device_path = device ? strdup(device) : NULL;
    ctx->fix_level = level;
    ctx->device_fd = -1;
    ctx->scan_fd = -1;
    ctx->vol = NULL;
    ctx->log_file = stdout;
    ctx->bad_cluster_capacity = 1024;
    ctx->bad_clusters = xmalloc(ctx->bad_cluster_capacity * sizeof(uint64_t));
    ctx->current_stage = STAGE_INIT;
    return ctx;
}

void linchkdsk_ctx_destroy(linchkdsk_ctx_t *ctx)
{
    if (!ctx) return;
    
    if (ctx->device_path) free(ctx->device_path);
    if (ctx->bad_clusters) free(ctx->bad_clusters);
    for (size_t i = 0; i < ctx->log_write_count; i++)
        free(ctx->log_writes[i].data);
    free(ctx->log_writes);
    for (size_t i = 0; i < ctx->log_undo_count; i++)
        free(ctx->log_undos[i].data);
    free(ctx->log_undos);
    free(ctx->scratch_rec);
    free(ctx->ref_set);
    free(ctx->mft_runs);
    free(ctx->logfile_runs);
    free(ctx->bitmap_runs);
    free(ctx->badclus_runs);
    if (ctx->computed_bitmap) free(ctx->computed_bitmap);
    if (ctx->mft_ctx) {
        /* TODO: free mft_ctx */
    }
    if (ctx->logfile_ctx) {
        /* TODO: free logfile_ctx */
    }
    free(ctx);
}

/* ============================================================
 * Check if volume is mounted
 * ============================================================ */
static bool is_mounted(const char *device)
{
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return false;
    
    char dev[256], mnt[256], fs[32];
    bool mounted = false;
    while (fscanf(f, "%255s %255s %31s", dev, mnt, fs) == 3) {
        if (strcmp(dev, device) == 0) {
            mounted = true;
            break;
        }
    }
    fclose(f);
    return mounted;
}

/* ============================================================
 * Force unmount volume
 * ============================================================ */
static int force_unmount(const char *device, bool verbose)
{
    if (!is_mounted(device)) return 0;
    
    if (verbose) linchkdsk_info(NULL, "Unmounting %s...", device);
    
    /* Try umount first */
    if (umount(device) == 0) {
        if (verbose) linchkdsk_info(NULL, "Unmounted successfully");
        return 0;
    }
    
    /* Try lazy unmount */
    if (umount2(device, MNT_DETACH) == 0) {
        if (verbose) linchkdsk_warning(NULL, "Lazy unmount used");
        return 0;
    }
    
    if (verbose) linchkdsk_error(NULL, "Failed to unmount: %s", strerror(errno));
    return -1;
}

/* ============================================================
 * Open block device with O_DIRECT
 * ============================================================ */
static int open_block_device(const char *device, bool readwrite)
{
    /* Plain buffered I/O: O_DIRECT would require sector-aligned buffers
     * for every read, which the repair stages do not guarantee. */
    int flags = readwrite ? O_RDWR : O_RDONLY;
    return open(device, flags);
}

/* ============================================================
 * Open volume: block device + libntfs-3g mount
 * ============================================================ */
int linchkdsk_open_volume(linchkdsk_ctx_t *ctx)
{
    bool readwrite = (chkdsk_can_write(ctx));
    
    /* Force unmount if requested */
    if (ctx->force_dismount) {
        if (force_unmount(ctx->device_path, ctx->verbose) != 0) {
            return -1;
        }
    } else if (is_mounted(ctx->device_path)) {
        linchkdsk_warning(ctx, "Volume is mounted. Use /x to force dismount.");
        if (readwrite) {
            linchkdsk_error(ctx, "Cannot repair mounted volume without /x");
            return -1;
        }
    }

    /* Open block device for ntfs3 ioctls */
    ctx->device_fd = open_block_device(ctx->device_path, readwrite);
    if (ctx->device_fd < 0) {
        linchkdsk_error(ctx, "Cannot open %s: %s", ctx->device_path, strerror(errno));
        return -1;
    }

    /* Dedicated O_DIRECT fd for cluster scanning: without it the block
     * layer readahead turns one unreadable sector into a 128 KiB failure
     * window, which would mark dozens of healthy clusters as bad. */
    ctx->scan_fd = open(ctx->device_path, O_RDONLY | O_DIRECT);
    if (ctx->scan_fd < 0)
        ctx->scan_fd = open(ctx->device_path, O_RDONLY);  /* fallback */

    /* Mount with libntfs-3g for metadata operations */
    ntfs_volume *vol = ntfs_mount(ctx->device_path, readwrite ? 0 : MS_RDONLY);
    if (!vol && readwrite) {
        /* libntfs-3g refuses to mount a dirty NTFS volume read-write (it
         * cannot replay the journal). Fall back to read-only so the check
         * can still report the problem, and force all write paths off. */
        linchkdsk_warning(ctx, "Cannot mount %s read-write (%s); "
                          "falling back to read-only",
                          ctx->device_path, strerror(errno));
        vol = ntfs_mount(ctx->device_path, MS_RDONLY);
        if (vol) {
            ctx->volume_readonly = true;
            linchkdsk_warning(ctx, "Volume is read-only for this run; "
                              "no repair will be attempted");
        }
    }
    if (!vol) {
        linchkdsk_error(ctx, "ntfs_mount failed: %s", strerror(errno));
        if (ctx->scan_fd >= 0) { close(ctx->scan_fd); ctx->scan_fd = -1; }
        close(ctx->device_fd);
        ctx->device_fd = -1;
        return -1;
    }
    ctx->vol = vol;
    if (!readwrite)
        ctx->volume_readonly = true;

    if (ctx->verbose) {
        linchkdsk_info(ctx, "Volume opened: %s (%s)",
                       ctx->device_path,
                       ctx->volume_readonly ? "read-only" : "read-write");
    }

    return 0;
}

/* ============================================================
 * Close volume
 * ============================================================ */
int linchkdsk_close_volume(linchkdsk_ctx_t *ctx)
{
    int ret = 0;
    
    if (ctx->vol) {
        if (ntfs_umount(ctx->vol, false) != 0) {
            linchkdsk_warning(ctx, "ntfs_umount failed: %s", strerror(errno));
            ret = -1;
        }
        ctx->vol = NULL;
    }
    
    if (ctx->scan_fd >= 0) {
        close(ctx->scan_fd);
        ctx->scan_fd = -1;
    }
    if (ctx->device_fd >= 0) {
        close(ctx->device_fd);
        ctx->device_fd = -1;
    }
    
    return ret;
}

/* ============================================================
 * Read BPB from boot sector (sector 0)
 * ============================================================ */
int linchkdsk_read_bpb(linchkdsk_ctx_t *ctx)
{
    /* Read first sector (512 bytes minimum) */
    uint8_t *buf = xmalloc(ctx->bytes_per_sector ? ctx->bytes_per_sector : 512);
    
    ssize_t r = pread(ctx->device_fd, buf, 512, 0);
    if (r < 512) {
        linchkdsk_error(ctx, "Failed to read boot sector: %s", strerror(errno));
        free(buf);
        return -1;
    }

    /* Verify NTFS signature */
    uint64_t sig = *(uint64_t*)(buf + 3);
    if (sig != NTFS_SIGNATURE) {
        linchkdsk_error(ctx, "Invalid NTFS signature: 0x%016lx (expected 0x%016lx)", 
                        sig, NTFS_SIGNATURE);
        free(buf);
        return -1;
    }

    /* Parse BPB */
    ntfs_bpb_t *bpb = (ntfs_bpb_t*)buf;
    ctx->bpb = *bpb;
    
    /* Convert from little-endian */
    ctx->bytes_per_sector = le16_to_cpu(bpb->bytes_per_sector);
    ctx->bytes_per_cluster = ctx->bytes_per_sector * bpb->sectors_per_cluster;
    ctx->bytes_per_cluster_bits = 0;
    while ((1u << ctx->bytes_per_cluster_bits) < ctx->bytes_per_cluster)
        ctx->bytes_per_cluster_bits++;
    ctx->total_clusters = le64_to_cpu(bpb->total_sectors) / bpb->sectors_per_cluster;
    ctx->mft_lcn = le64_to_cpu(bpb->mft_lcn);
    ctx->mftmirr_lcn = le64_to_cpu(bpb->mftmirr_lcn);
    ctx->volume_serial = le64_to_cpu(bpb->volume_serial);
    
    /* Clusters per FRS (signed):
     *   > 0 : record occupies N clusters
     *   < 0 : record size is 2^(-N) bytes */
    int32_t cpf = (int32_t)bpb->clusters_per_frs;
    if (cpf > 0) {
        ctx->bytes_per_frs = (uint32_t)cpf * ctx->bytes_per_cluster;
    } else {
        ctx->bytes_per_frs = (uint32_t)(1ULL << (-cpf));
    }
    
    /* Validate */
    if (ctx->bytes_per_sector != 512 && ctx->bytes_per_sector != 1024 &&
        ctx->bytes_per_sector != 2048 && ctx->bytes_per_sector != 4096) {
        linchkdsk_error(ctx, "Invalid bytes_per_sector: %u", ctx->bytes_per_sector);
        free(buf);
        return -1;
    }
    
    if (bpb->sectors_per_cluster == 0 || (bpb->sectors_per_cluster & (bpb->sectors_per_cluster - 1)) != 0) {
        linchkdsk_error(ctx, "Invalid sectors_per_cluster: %u", bpb->sectors_per_cluster);
        free(buf);
        return -1;
    }

    /* Try to get more info via ntfs3 ioctl */
    struct ntfs_volume_data vd;
    if (ntfs3_ioctl_get_volume_data(ctx->device_fd, &vd) == 0) {
        ctx->vd = vd;
        if (ctx->verbose) {
            linchkdsk_info(ctx, "ntfs3 ioctl: serial=0x%lx clusters=%lu free=%lu",
                           vd.volume_serial_number, vd.total_clusters, vd.free_clusters);
        }
    } else if (ctx->verbose) {
        linchkdsk_info(ctx, "ntfs3 ioctl not available, using BPB only");
    }

    free(buf);
    
    if (ctx->verbose) {
        linchkdsk_info(ctx, "BPB: sector=%u cluster=%u FRS=%u total_clusters=%lu mft_lcn=%lu",
                       ctx->bytes_per_sector, ctx->bytes_per_cluster, ctx->bytes_per_frs,
                       ctx->total_clusters, ctx->mft_lcn);
    }
    
    return 0;
}

/* ============================================================
 * Read raw clusters from device
 * ============================================================ */
int linchkdsk_read_clusters(linchkdsk_ctx_t *ctx, uint64_t lcn, uint32_t count, void *buf)
{
    uint64_t offset = lcn * ctx->bytes_per_cluster;
    size_t size = count * ctx->bytes_per_cluster;
    ssize_t r = pread(ctx->device_fd, buf, size, offset);
    return (r == (ssize_t)size) ? 0 : -1;
}

/* ============================================================
 * Write raw clusters to device (repair mode only)
 * ============================================================ */
int linchkdsk_write_clusters(linchkdsk_ctx_t *ctx, uint64_t lcn, uint32_t count, const void *buf)
{
    if (!chkdsk_can_write(ctx)) {
        linchkdsk_warning(ctx, "Write attempted in read-only mode");
        return -1;
    }
    
    uint64_t offset = lcn * ctx->bytes_per_cluster;
    size_t size = count * ctx->bytes_per_cluster;
    ssize_t r = pwrite(ctx->device_fd, buf, size, offset);
    return (r == (ssize_t)size) ? 0 : -1;
}

/* ============================================================
 * Read attribute data via libntfs-3g
 * ============================================================ */
ntfs_attr *linchkdsk_attr_open(linchkdsk_ctx_t *ctx, MFT_REF mref, uint32_t type, 
                                const char *name, uint32_t name_len)
{
    if (!ctx->vol) return NULL;
    
    ntfs_inode *ni = ntfs_inode_open(ctx->vol, mft_ref_number(mref));
    if (!ni) return NULL;
    
    ntfschar namebuf[256];
    ntfschar *nm = name ? NTFS_NAME_CONV(name, namebuf) : NULL;
    ntfs_attr *attr = ntfs_attr_open(ni, type, nm, name_len);
    if (!attr) {
        ntfs_inode_close(ni);
        return NULL;
    }
    /* The inode must stay open while the attribute is in use; it is
     * released in linchkdsk_attr_close(). */
    return attr;
}

int linchkdsk_attr_read(ntfs_attr *attr, uint64_t offset, uint8_t *buf, uint32_t size)
{
    return ntfs_attr_pread(attr, offset, size, buf);
}

void linchkdsk_attr_close(ntfs_attr *attr)
{
    if (!attr) return;
    ntfs_inode *ni = NTFS_ATTR_INODE(attr);
    ntfs_attr_close(attr);
    if (ni) ntfs_inode_close(ni);
}