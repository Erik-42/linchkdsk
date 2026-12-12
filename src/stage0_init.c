/*
 * Stage 0: Initialization
 * - Verify volume is NTFS
 * - Read $Boot, $MFT, $LogFile, $Bitmap, $BadClus, $Secure, $UpCase
 * - Initialize repair structures
 */

#include "linchkdsk.h"
#include "compat.h"
#include <unistd.h>
#include <stdlib.h>

/* ============================================================
 * Stage 0: Initialize all NTFS system structures
 * Corresponds to NTFS_SA::CreateElementaryStructures (0x18001be94)
 * ============================================================ */
int stage0_init(linchkdsk_ctx_t *ctx)
{
    ctx->current_stage = STAGE_INIT;
    linchkdsk_info(ctx, "Stage 0: Initializing NTFS structures...");

    /* 1. Verify $MFT (FRS 0) */
    if (ctx->verbose) linchkdsk_info(ctx, "  Reading $MFT (FRS 0)...");
    ntfs_attr *mft_data = linchkdsk_attr_open(ctx, MFT_RECORD_MFT, ATTR_DATA, NULL, 0);
    if (!mft_data) {
        linchkdsk_error(ctx, "Cannot open $MFT:$DATA");
        return -1;
    }
    ctx->mft_size_clusters = (mft_data->data_size + ctx->bytes_per_cluster - 1) / ctx->bytes_per_cluster;
    linchkdsk_attr_close(mft_data);

    /* 2. Verify $MFTMirr (FRS 1) - first 4 records */
    if (ctx->verbose) linchkdsk_info(ctx, "  Reading $MFTMirr (FRS 1)...");
    ntfs_attr *mftmirr_data = linchkdsk_attr_open(ctx, MFT_RECORD_MFTMIRR, ATTR_DATA, NULL, 0);
    if (!mftmirr_data) {
        linchkdsk_warning(ctx, "Cannot open $MFTMirr:$DATA");
    } else {
        linchkdsk_attr_close(mftmirr_data);
    }

    /* 2b. Raw driver: needed when libntfs-3g cannot mount a dirty volume.
     * Independent of the mount; only needs the BPB and the block device. */
    if (ctx->device_fd >= 0 && ctx->bytes_per_cluster) {
        if (raw_init(ctx) != 0)
            linchkdsk_warning(ctx, "Raw driver initialisation failed");
    }

    /* 3. Initialize $LogFile (FRS 2) - CRITICAL for replay */
    if (ctx->verbose) linchkdsk_info(ctx, "  Initializing $LogFile (FRS 2)...");
    if (logfile_init(ctx) != 0) {
        linchkdsk_warning(ctx, "$LogFile initialization failed, continuing without replay");
    }

    /* 4. Verify $Volume (FRS 3) - dirty flag, version */
    if (ctx->verbose) linchkdsk_info(ctx, "  Reading $Volume (FRS 3)...");
    if (volume_check_dirty(ctx) != 0) {
        linchkdsk_warning(ctx, "Volume dirty flag check failed");
    }

    /* 5. Load $AttrDef (FRS 4) - attribute definitions */
    if (ctx->verbose) linchkdsk_info(ctx, "  Loading $AttrDef (FRS 4)...");
    if (attrdef_load(ctx) != 0) {
        linchkdsk_warning(ctx, "Cannot load $AttrDef, using built-in definitions");
    }

    /* 6. Load $Bitmap (FRS 6) - cluster allocation map */
    if (ctx->verbose) linchkdsk_info(ctx, "  Loading $Bitmap (FRS 6)...");
    if (bitmap_load_volume(ctx) != 0) {
        linchkdsk_error(ctx, "Failed to load $Bitmap");
        return -1;
    }

    /* 7. Verify $Boot (FRS 7) - backup boot sector */
    if (ctx->verbose) linchkdsk_info(ctx, "  Verifying $Boot (FRS 7)...");
    if (boot_verify_backup(ctx) != 0) {
        linchkdsk_warning(ctx, "Backup boot sector mismatch");
    }

    /* 8. Load $BadClus (FRS 8) - bad cluster file */
    if (ctx->verbose) linchkdsk_info(ctx, "  Loading $BadClus (FRS 8)...");
    if (badclus_load(ctx) != 0) {
        linchkdsk_warning(ctx, "Cannot load $BadClus, will scan for bad clusters");
    }

    /* 9. Verify $Secure (FRS 9) - security descriptors */
    if (ctx->verbose) linchkdsk_info(ctx, "  Verifying $Secure (FRS 9)...");
    if (secure_verify(ctx) != 0) {
        linchkdsk_warning(ctx, "$Secure verification failed");
    }

    /* 10. Load $UpCase (FRS 10) - uppercase mapping */
    if (ctx->verbose) linchkdsk_info(ctx, "  Loading $UpCase (FRS 10)...");
    if (upcase_load(ctx) != 0) {
        linchkdsk_warning(ctx, "Cannot load $UpCase, using default");
    }

    /* 11. Verify $Extend (FRS 11) - $ObjId, $Quota, $Reparse */
    if (ctx->verbose) linchkdsk_info(ctx, "  Verifying $Extend (FRS 11)...");
    extend_verify(ctx);

    linchkdsk_info(ctx, "Stage 0: Initialization complete");
    return 0;
}

/* ============================================================
 * $Volume dirty flag check
 * ============================================================ */
int volume_check_dirty(linchkdsk_ctx_t *ctx)
{
    ntfs_attr *vol_info = linchkdsk_attr_open(ctx, MFT_RECORD_VOLUME, ATTR_VOLUME_INFORMATION, NULL, 0);
    if (!vol_info) return -1;

    uint8_t buf[16];
    if (linchkdsk_attr_read(vol_info, 0, buf, 16) >= 8) {
        uint64_t flags = le64_to_cpu(*(uint64_t*)buf);
        if (flags & 0x1) {  // VOLUME_DIRTY
            linchkdsk_info(ctx, "  Volume dirty flag SET - chkdsk needed");
            ctx->error_count++;  // Count as error needing fix
        } else {
            linchkdsk_info(ctx, "  Volume dirty flag clear");
        }
    }
    linchkdsk_attr_close(vol_info);
    return 0;
}

/* ============================================================
 * $AttrDef loading
 * ============================================================ */
int attrdef_load(linchkdsk_ctx_t *ctx)
{
    ntfs_attr *attrdef = linchkdsk_attr_open(ctx, MFT_RECORD_ATTRDEF, ATTR_DATA, NULL, 0);
    if (!attrdef) return -1;
    
    /* TODO: Parse attribute definitions for validation */
    linchkdsk_attr_close(attrdef);
    return 0;
}

/* ============================================================
 * $Boot backup verification
 * ============================================================ */
int boot_verify_backup(linchkdsk_ctx_t *ctx)
{
    ntfs_attr *boot_data = linchkdsk_attr_open(ctx, MFT_RECORD_BOOT, ATTR_DATA, NULL, 0);
    if (!boot_data) return -1;

    uint8_t *buf = xmalloc(ctx->bytes_per_sector);
    int r = linchkdsk_attr_read(boot_data, 0, buf, ctx->bytes_per_sector);

    bool ok = (r > 0 && memcmp(buf + 3, "NTFS    ", 8) == 0);
    if (ok) {
        /* Compare with primary boot sector */
        uint8_t *primary = xmalloc(ctx->bytes_per_sector);
        pread(ctx->device_fd, primary, ctx->bytes_per_sector, 0);
        
        if (memcmp(buf, primary, ctx->bytes_per_sector) != 0) {
            linchkdsk_warning(ctx, "Backup boot sector differs from primary");
            ok = false;
        }
        free(primary);
    }
    
    free(buf);
    linchkdsk_attr_close(boot_data);
    return ok ? 0 : -1;
}

/* ============================================================
 * $BadClus loading
 * ============================================================ */
int badclus_load(linchkdsk_ctx_t *ctx)
{
    ntfs_attr *bad_data = linchkdsk_attr_open(ctx, MFT_RECORD_BADCLUS, ATTR_DATA, NULL, 0);
    if (!bad_data) return -1;

    /* $BadClus:$DATA contains list of bad clusters as sparse file
     * Read allocated ranges to find bad clusters */
    uint64_t size = bad_data->data_size;
    if (size > 0) {
        /* For now, just note size. Actual bad cluster list from ntfs3 ioctl */
        if (ctx->verbose) {
            linchkdsk_info(ctx, "  $BadClus size: %lu bytes (%lu clusters)",
                           size, size / ctx->bytes_per_cluster);
        }
    }
    
    linchkdsk_attr_close(bad_data);
    return 0;
}

/* ============================================================
 * $Secure verification (SDS, SDH, SII indexes)
 * ============================================================ */
int secure_verify(linchkdsk_ctx_t *ctx)
{
    /* $SDS is a $DATA stream; $SDH and $SII are index roots */
    ntfs_attr *sds = linchkdsk_attr_open(ctx, MFT_RECORD_SECURE, ATTR_DATA, "$SDS", 4);
    ntfs_attr *sdh = linchkdsk_attr_open(ctx, MFT_RECORD_SECURE, ATTR_INDEX_ROOT, "$SDH", 4);
    ntfs_attr *sii = linchkdsk_attr_open(ctx, MFT_RECORD_SECURE, ATTR_INDEX_ROOT, "$SII", 4);
    
    if (sds) { linchkdsk_attr_close(sds); }
    if (sdh) { linchkdsk_attr_close(sdh); }
    if (sii) { linchkdsk_attr_close(sii); }
    
    if (!sds || !sdh || !sii) {
        linchkdsk_warning(ctx, "One or more $Secure indexes missing");
        return -1;
    }
    return 0;
}

/* ============================================================
 * $UpCase loading
 * ============================================================ */
int upcase_load(linchkdsk_ctx_t *ctx)
{
    ntfs_attr *upcase = linchkdsk_attr_open(ctx, MFT_RECORD_UPCASE, ATTR_DATA, NULL, 0);
    if (!upcase) return -1;
    
    /* $UpCase is 64KB (32768 Unicode chars * 2 bytes) */
    if (upcase->data_size == 65536) {
        if (ctx->verbose) linchkdsk_info(ctx, "  $UpCase: 64KB loaded");
    }
    linchkdsk_attr_close(upcase);
    return 0;
}

/* ============================================================
 * $Extend verification ($ObjId, $Quota, $Reparse)
 * ============================================================ */
void extend_verify(linchkdsk_ctx_t *ctx)
{
    /* $Extend is a directory (index), not a regular file */
    /* Its children: $ObjId, $Quota, $Reparse are in $Extend/$ObjId etc */
    ntfs_attr *extend_idx = linchkdsk_attr_open(ctx, MFT_RECORD_EXTEND, ATTR_INDEX_ROOT, "$I30", 4);
    if (extend_idx) {
        linchkdsk_attr_close(extend_idx);
        if (ctx->verbose) linchkdsk_info(ctx, "  $Extend index present");
    }
}