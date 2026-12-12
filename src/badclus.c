/*
 * Bad cluster handling - scan, recover, update $BadClus and $Bitmap
 * Corresponds to NTFS_BAD_CLUSTER_FILE class in untfs.dll
 */

#include "linchkdsk.h"
#include "compat.h"
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

/* ============================================================
 * Scan allocated clusters for bad sectors
 * ============================================================ */
int badclus_scan_allocated(linchkdsk_ctx_t *ctx)
{
    linchkdsk_info(ctx, "Stage 4: Verifying file data (bad cluster scan)...");

    if (!ctx->volume_bitmap) {
        linchkdsk_error(ctx, "  $Bitmap not loaded");
        return -1;
    }

    linchkdsk_stage_start(ctx, STAGE_DATA, ctx->bitmap_size_bits);
    
    uint64_t bad_found = 0;
    void *read_buf = NULL;
    if (posix_memalign(&read_buf, 4096, ctx->bytes_per_cluster) != 0 || !read_buf)
        read_buf = xmalloc(ctx->bytes_per_cluster);
    
    for (uint64_t lcn = 0; lcn < ctx->bitmap_size_bits; lcn++) {
        if (!bitmap_test_bit(ctx->volume_bitmap, lcn)) continue;
        
        /* Try to read cluster */
        ssize_t r = pread(ctx->scan_fd >= 0 ? ctx->scan_fd : ctx->device_fd,
                          read_buf, ctx->bytes_per_cluster,
                          lcn * ctx->bytes_per_cluster);
        
        if (r != (ssize_t)ctx->bytes_per_cluster) {
            /* Read error - mark as bad */
            linchkdsk_warning(ctx, "  Bad cluster detected at LCN %lu", lcn);
            bitmap_mark_bad(ctx, lcn, 1);
            bad_found++;
        }
        
        if (lcn % 10000 == 0) {
            linchkdsk_stage_update(ctx, lcn, "Scanning cluster %lu", lcn);
        }
    }
    
    free(read_buf);
    linchkdsk_stage_done(ctx);
    
    linchkdsk_info(ctx, "Stage 4 complete: %lu bad clusters found", bad_found);
    return 0;
}

/* ============================================================
 * Scan free clusters for bad sectors
 * ============================================================ */
int badclus_scan_free(linchkdsk_ctx_t *ctx)
{
    linchkdsk_info(ctx, "Stage 5: Verifying free space...");

    if (!ctx->volume_bitmap) return -1;

    linchkdsk_stage_start(ctx, STAGE_FREE, ctx->bitmap_size_bits);
    
    uint64_t bad_found = 0;
    void *read_buf = NULL;
    if (posix_memalign(&read_buf, 4096, ctx->bytes_per_cluster) != 0 || !read_buf)
        read_buf = xmalloc(ctx->bytes_per_cluster);
    
    for (uint64_t lcn = 0; lcn < ctx->bitmap_size_bits; lcn++) {
        if (bitmap_test_bit(ctx->volume_bitmap, lcn)) continue;
        
        /* Try to read free cluster */
        ssize_t r = pread(ctx->scan_fd >= 0 ? ctx->scan_fd : ctx->device_fd,
                          read_buf, ctx->bytes_per_cluster,
                          lcn * ctx->bytes_per_cluster);
        
        if (r != (ssize_t)ctx->bytes_per_cluster) {
            linchkdsk_warning(ctx, "  Bad free cluster at LCN %lu", lcn);
            bitmap_mark_bad(ctx, lcn, 1);
            bad_found++;
        }
        
        if (lcn % 10000 == 0) {
            linchkdsk_stage_update(ctx, lcn, "Scanning free %lu", lcn);
        }
    }
    
    free(read_buf);
    linchkdsk_stage_done(ctx);
    
    linchkdsk_info(ctx, "Stage 5 complete: %lu bad clusters in free space", bad_found);
    return 0;
}

/* ============================================================
 * Attempt to recover data from bad clusters
 * Multi-read with ECC, then relocate if possible
 * ============================================================ */
int badclus_recover(linchkdsk_ctx_t *ctx, uint64_t lcn)
{
    /* Detection only: prove whether the cluster is readable today.
     * Relocating the data requires rewriting the owner attribute's mapping
     * pairs, which is not implemented yet, so we must not move anything. */
    void *buf = NULL;
    if (posix_memalign(&buf, 4096, ctx->bytes_per_cluster) != 0 || !buf)
        buf = xmalloc(ctx->bytes_per_cluster);
    bool readable = false;

    for (int attempt = 0; attempt < 3 && !readable; attempt++) {
        ssize_t r = pread(ctx->scan_fd >= 0 ? ctx->scan_fd : ctx->device_fd,
                          buf, ctx->bytes_per_cluster,
                          lcn * ctx->bytes_per_cluster);
        if (r == (ssize_t)ctx->bytes_per_cluster)
            readable = true;
        else
            usleep(1000);
    }
    free(buf);

    if (readable) {
        linchkdsk_info(ctx, "    cluster %lu is readable again "
                       "(relocation not implemented)", lcn);
    } else {
        linchkdsk_warning(ctx, "    cluster %lu still unreadable; "
                          "kept allocated, relocation not implemented", lcn);
    }
    return readable ? 0 : -1;
}

/* ============================================================
 * Update $BadClus file with new bad clusters
 * ============================================================ */
int badclus_mark_lcn_raw(linchkdsk_ctx_t *ctx, uint64_t lcn)
{
    raw_run_t *runs = NULL;
    size_t n = 0;
    if (raw_get_data_runs(ctx, MFT_RECORD_BADCLUS, "$Bad", &runs, &n) != 0)
        return -1;

    /* Already mapped as a real (bad) cluster? */
    for (size_t i = 0; i < n; i++) {
        if (runs[i].lcn == RAW_LCN_HOLE)
            continue;
        if (lcn >= runs[i].lcn && lcn < runs[i].lcn + runs[i].len) {
            free(runs);
            return 0;
        }
    }

    /* Merge with an immediately preceding/following bad-cluster run. */
    for (size_t i = 0; i < n; i++) {
        if (runs[i].lcn == RAW_LCN_HOLE || runs[i].vcn != runs[i].lcn)
            continue;
        if (runs[i].lcn + runs[i].len == lcn) {
            runs[i].len++;
            int rc = raw_set_data_runs(ctx, MFT_RECORD_BADCLUS, "$Bad", runs, n, true);
            free(runs);
            return rc;
        }
        if (lcn + 1 == runs[i].lcn) {
            runs[i].vcn--;
            runs[i].lcn--;
            runs[i].len++;
            int rc = raw_set_data_runs(ctx, MFT_RECORD_BADCLUS, "$Bad", runs, n, true);
            free(runs);
            return rc;
        }
    }

    /* Split the sparse run that covers this VCN into pre/bad/post. */
    for (size_t i = 0; i < n; i++) {
        if (runs[i].lcn != RAW_LCN_HOLE)
            continue;
        if (lcn < runs[i].vcn || lcn >= runs[i].vcn + runs[i].len)
            continue;

        uint64_t v = runs[i].vcn, len = runs[i].len;
        raw_run_t *out = xmalloc((n + 2) * sizeof(*out));
        size_t k = 0;
        for (size_t j = 0; j < i; j++)
            out[k++] = runs[j];

        if (lcn > v) {
            out[k].vcn = v;
            out[k].lcn = RAW_LCN_HOLE;
            out[k].len = lcn - v;
            k++;
        }
        out[k].vcn = lcn;
        out[k].lcn = lcn;
        out[k].len = 1;
        k++;
        if (lcn + 1 < v + len) {
            out[k].vcn = lcn + 1;
            out[k].lcn = RAW_LCN_HOLE;
            out[k].len = v + len - (lcn + 1);
            k++;
        }
        for (size_t j = i + 1; j < n; j++)
            out[k++] = runs[j];

        int rc = raw_set_data_runs(ctx, MFT_RECORD_BADCLUS, "$Bad", out, k, true);
        free(out);
        free(runs);
        return rc;
    }

    free(runs);
    return -1;
}

int badclus_update_file(linchkdsk_ctx_t *ctx)
{
    if (!chkdsk_can_write(ctx) || ctx->bad_cluster_count == 0)
        return 0;
    if (!ctx->raw_ready) {
        linchkdsk_warning(ctx, "  $BadClus update needs the raw driver");
        return -1;
    }

    uint64_t ok = 0;
    for (size_t i = 0; i < ctx->bad_cluster_count; i++) {
        if (badclus_mark_lcn_raw(ctx, ctx->bad_clusters[i]) == 0)
            ok++;
    }

    if (ok == ctx->bad_cluster_count)
        linchkdsk_info(ctx, "  $BadClus updated with %lu bad clusters", ok);
    else
        linchkdsk_warning(ctx, "  $BadClus: only %lu/%lu bad clusters could be "
                          "recorded (mapping pairs did not fit)",
                          ok, ctx->bad_cluster_count);
    return ok == ctx->bad_cluster_count ? 0 : -1;
}

#if 0
int badclus_update_file_unused(linchkdsk_ctx_t *ctx)
{
    if (!chkdsk_can_write(ctx) || ctx->bad_cluster_count == 0) return 0;
    
    linchkdsk_info(ctx, "  Updating $BadClus with %lu bad clusters", ctx->bad_cluster_count);
    
    ntfs_attr *bad_attr = linchkdsk_attr_open(ctx, MFT_RECORD_BADCLUS, ATTR_DATA, NULL, 0);
    if (!bad_attr) return -1;
    
    /* $BadClus:$DATA is a sparse file containing bad cluster LCNs
     * Format: each bad cluster = 8 bytes (LCN) */
    uint64_t data_size = ctx->bad_cluster_count * 8;
    uint8_t *data = xmalloc(data_size);
    
    for (size_t i = 0; i < ctx->bad_cluster_count; i++) {
        *(uint64_t*)(data + i * 8) = cpu_to_le64(ctx->bad_clusters[i]);
    }
    
    /* Write to $BadClus (this extends the sparse file) */
    ssize_t r = ntfs_attr_pwrite(bad_attr, 0, data_size, data);
    if (r < 0) {
        linchkdsk_error(ctx, "  Failed to write $BadClus");
    }
    
    free(data);
    linchkdsk_attr_close(bad_attr);
    return r > 0 ? 0 : -1;
}
#endif

/* Copy a readable bad cluster to a free cluster and repoint the owner. */
int badclus_relocate(linchkdsk_ctx_t *ctx, uint64_t lcn)
{
    if (!chkdsk_can_write(ctx) || !ctx->raw_ready)
        return -1;

    uint64_t recno, vcn;
    if (raw_find_owner(ctx, lcn, &recno, &vcn) != 0)
        return -1;

    void *buf = NULL;
    if (posix_memalign(&buf, 4096, ctx->bytes_per_cluster) != 0 || !buf)
        buf = xmalloc(ctx->bytes_per_cluster);

    bool readable = false;
    for (int attempt = 0; attempt < 3 && !readable; attempt++) {
        ssize_t r = pread(ctx->scan_fd >= 0 ? ctx->scan_fd : ctx->device_fd,
                          buf, ctx->bytes_per_cluster,
                          lcn * ctx->bytes_per_cluster);
        readable = (r == (ssize_t)ctx->bytes_per_cluster);
        if (!readable)
            usleep(1000);
    }
    if (!readable) {
        free(buf);
        return -1;
    }

    uint64_t new_lcn;
    if (bitmap_find_free(ctx, 1, &new_lcn) != 0) {
        free(buf);
        return -1;
    }

    ssize_t w = pwrite(ctx->device_fd, buf, ctx->bytes_per_cluster,
                       (off_t)new_lcn * ctx->bytes_per_cluster);
    free(buf);
    if (w != (ssize_t)ctx->bytes_per_cluster)
        return -1;

    raw_run_t *runs = NULL;
    size_t n = 0;
    if (raw_get_data_runs(ctx, recno, NULL, &runs, &n) != 0)
        return -1;

    raw_run_t *out = xmalloc((n + 2) * sizeof(*out));
    size_t k = 0;
    bool done = false;
    for (size_t i = 0; i < n; i++) {
        raw_run_t run = runs[i];
        bool hit = (run.lcn != RAW_LCN_HOLE && lcn >= run.lcn &&
                    lcn < run.lcn + run.len);
        if (!hit) {
            out[k++] = run;
            continue;
        }

        uint64_t rel = lcn - run.lcn;
        if (rel > 0) {
            out[k].vcn = run.vcn;
            out[k].lcn = run.lcn;
            out[k].len = rel;
            k++;
        }
        out[k].vcn = vcn;
        out[k].lcn = new_lcn;
        out[k].len = 1;
        k++;
        if (rel + 1 < run.len) {
            out[k].vcn = vcn + 1;
            out[k].lcn = run.lcn + rel + 1;
            out[k].len = run.len - rel - 1;
            k++;
        }
        done = true;
    }

    int rc = -1;
    if (done)
        rc = raw_set_data_runs(ctx, recno, NULL, out, k, false);
    free(out);
    free(runs);
    if (rc != 0)
        return -1;

    /* Old cluster stays allocated and becomes bad; new one is in use. */
    bitmap_set_bit(ctx->volume_bitmap, new_lcn);
    linchkdsk_info(ctx, "    cluster %lu relocated to %lu (FRS %lu vcn %lu)",
                   lcn, new_lcn, recno, vcn);
    return 0;
}
