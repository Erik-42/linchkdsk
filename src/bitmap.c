/*
 * Bitmap operations: load $Bitmap, compute from MFT, reconcile
 * Corresponds to NTFS_BITMAP class in untfs.dll
 */

#include "linchkdsk.h"
#include "compat.h"
#include <errno.h>

/* ============================================================
 * Load $Bitmap from disk (FRS 6)
 * Corresponds to NTFS_BITMAP::Initialize + Read
 * ============================================================ */
int bitmap_load_volume(linchkdsk_ctx_t *ctx)
{
    ntfs_attr *bmp_attr = linchkdsk_attr_open(ctx, MFT_RECORD_BITMAP, ATTR_DATA, NULL, 0);
    if (!bmp_attr) {
        linchkdsk_error(ctx, "Cannot open $Bitmap:$DATA");
        return -1;
    }

    uint64_t bmp_size_bits = ctx->total_clusters;
    uint64_t bmp_size_bytes = (bmp_size_bits + 7) / 8;
    
    if (ctx->verbose) {
        linchkdsk_info(ctx, "  $Bitmap: %lu clusters = %lu bytes", bmp_size_bits, bmp_size_bytes);
    }

    /* Never read more than the attribute actually holds */
    if (bmp_attr->data_size < bmp_size_bytes) {
        bmp_size_bytes = bmp_attr->data_size;
    }
    uint64_t full_bits = ctx->total_clusters;
    bmp_size_bytes = (full_bits + 7) / 8;

    /* Allocate buffer */
    ctx->volume_bitmap = calloc(1, bmp_size_bytes);
    if (!ctx->volume_bitmap) {
        linchkdsk_error(ctx, "Failed to allocate bitmap buffer (%lu bytes)", bmp_size_bytes);
        linchkdsk_attr_close(bmp_attr);
        return -1;
    }
    ctx->bitmap_size_bits = bmp_size_bits;

    /* Read bitmap data */
    ssize_t r = linchkdsk_attr_read(bmp_attr, 0, ctx->volume_bitmap, bmp_size_bytes);
    if (r < 0) {
        linchkdsk_error(ctx, "Failed to read $Bitmap data (size=%lu, attr_size=%lu, errno=%d)",
                        bmp_size_bytes, (unsigned long)bmp_attr->data_size, errno);
        free(ctx->volume_bitmap);
        ctx->volume_bitmap = NULL;
        linchkdsk_attr_close(bmp_attr);
        return -1;
    }

    linchkdsk_attr_close(bmp_attr);
    
    if (ctx->verbose) {
        /* Count allocated clusters */
        uint64_t allocated = 0;
        for (uint64_t i = 0; i < bmp_size_bytes; i++) {
            allocated += __builtin_popcount(ctx->volume_bitmap[i]);
        }
        linchkdsk_info(ctx, "  $Bitmap: %lu/%lu clusters allocated (%.1f%%)",
                       allocated, bmp_size_bits, 
                       (double)allocated * 100.0 / bmp_size_bits);
    }
    
    return 0;
}

/* ============================================================
 * Compute allocation bitmap by walking MFT
 * Corresponds to NTFS_BITMAP::Verify - build from MFT extent data
 * ============================================================ */
int bitmap_compute_from_mft(linchkdsk_ctx_t *ctx)
{
    uint64_t bmp_size_bytes = (ctx->bitmap_size_bits + 7) / 8;

    free(ctx->computed_bitmap);
    ctx->computed_bitmap = xzalloc(bmp_size_bytes);
    ctx->bitmap_compute_complete = false;

    /* Cluster 0 always holds the boot sector / $Boot. */
    bitmap_set_bit(ctx->computed_bitmap, 0);

    /* Exact MFT record count from $MFT:$DATA when possible. */
    uint64_t mft_records = ctx->mft_size_clusters * ctx->bytes_per_cluster /
                           ctx->bytes_per_frs;
    ntfs_attr *mft_attr = linchkdsk_attr_open(ctx, MFT_RECORD_MFT, ATTR_DATA, NULL, 0);
    if (mft_attr) {
        uint64_t exact = (mft_attr->data_size + ctx->bytes_per_frs - 1) /
                         ctx->bytes_per_frs;
        if (exact > 0)
            mft_records = exact;
        linchkdsk_attr_close(mft_attr);
    }

    uint64_t marked = 0;
    uint64_t attrs_seen = 0;
    uint64_t runlist_errors = 0;

    for (uint64_t i = 0; i < mft_records; i++) {
        ntfs_inode *ni = ntfs_inode_open(ctx->vol, i);
        if (!ni)
            continue;

        ntfs_attr_search_ctx *ac = ntfs_attr_get_search_ctx(ni, NULL);
        if (ac) {
            while (ntfs_attrs_walk(ac) == 0) {
                ATTR_RECORD *a = ac->attr;
                if (!a || !a->non_resident)
                    continue;

                attrs_seen++;
                runlist_element *rl = ntfs_mapping_pairs_decompress(ctx->vol, a, NULL);
                if (!rl) {
                    runlist_errors++;
                    continue;
                }
                for (runlist_element *r = rl; r->length > 0; r++) {
                    if (r->lcn < 0)      /* hole / sparse / not mapped */
                        continue;
                    for (int64_t k = 0; k < r->length; k++) {
                        uint64_t c = (uint64_t)(r->lcn + k);
                        if (c >= ctx->bitmap_size_bits)
                            break;
                        if (!bitmap_test_bit(ctx->computed_bitmap, c)) {
                            bitmap_set_bit(ctx->computed_bitmap, c);
                            marked++;
                        }
                    }
                }
                free(rl);
            }
            ntfs_attr_put_search_ctx(ac);
        }
        ntfs_inode_close(ni);
    }

    ctx->bitmap_compute_complete = (runlist_errors == 0);
    if (ctx->verbose) {
        linchkdsk_info(ctx, "  Computed bitmap: %lu clusters in use, "
                       "%lu non-resident attrs, %lu runlist errors%s",
                       marked, attrs_seen, runlist_errors,
                       ctx->bitmap_compute_complete ? "" : " (INCOMPLETE)");
    }
    return 0;
}

/* ============================================================
 * Reconcile volume bitmap with computed bitmap
 * Corresponds to NTFS_BITMAP::Verify + Fix
 * ============================================================ */
static bool bitmap_is_bad_cluster(linchkdsk_ctx_t *ctx, uint64_t cluster)
{
    for (size_t i = 0; i < ctx->bad_cluster_count; i++)
        if (ctx->bad_clusters[i] == cluster)
            return true;
    return false;
}

int bitmap_write_volume(linchkdsk_ctx_t *ctx)
{
    if (!chkdsk_can_write(ctx) || !ctx->volume_bitmap)
        return -1;

    uint64_t bmp_size_bytes = (ctx->bitmap_size_bits + 7) / 8;
    ntfs_attr *bmp_attr = linchkdsk_attr_open(ctx, MFT_RECORD_BITMAP, ATTR_DATA, NULL, 0);
    if (!bmp_attr) {
        linchkdsk_error(ctx, "Cannot open $Bitmap:$DATA for writing");
        return -1;
    }
    /* Never write past the real attribute size. */
    if (bmp_size_bytes > bmp_attr->data_size)
        bmp_size_bytes = bmp_attr->data_size;

    ssize_t r = ntfs_attr_pwrite(bmp_attr, 0, bmp_size_bytes, ctx->volume_bitmap);
    linchkdsk_attr_close(bmp_attr);
    if (r != (ssize_t)bmp_size_bytes) {
        linchkdsk_error(ctx, "Failed to write $Bitmap");
        return -1;
    }
    return 0;
}

int bitmap_reconcile(linchkdsk_ctx_t *ctx)
{
    if (!ctx->volume_bitmap || !ctx->computed_bitmap) {
        linchkdsk_error(ctx, "Bitmaps not initialized");
        return -1;
    }
    if (!ctx->bitmap_compute_complete && chkdsk_can_write(ctx)) {
        linchkdsk_warning(ctx, "  Computed bitmap incomplete: only setting bits, "
                          "never clearing any allocation");
    }

    uint64_t bmp_size_bytes = (ctx->bitmap_size_bits + 7) / 8;
    uint64_t lost = 0, cross = 0, fixed = 0;

    for (uint64_t byte_idx = 0; byte_idx < bmp_size_bytes; byte_idx++) {
        uint8_t diff = ctx->volume_bitmap[byte_idx] ^ ctx->computed_bitmap[byte_idx];
        if (!diff)
            continue;

        for (int bit = 0; bit < 8; bit++) {
            if (!(diff & (1 << bit)))
                continue;
            uint64_t cluster = byte_idx * 8 + bit;
            if (cluster >= ctx->bitmap_size_bits)
                break;

            bool vol_set = ctx->volume_bitmap[byte_idx] & (1 << bit);
            bool cmp_set = ctx->computed_bitmap[byte_idx] & (1 << bit);
            bool is_bad  = bitmap_is_bad_cluster(ctx, cluster);

            if (vol_set && !cmp_set) {
                /* Allocated in $Bitmap but not backed by any attribute run. */
                if (!ctx->bitmap_compute_complete || is_bad) {
                    /* Cannot prove it is free (or it is a known bad cluster):
                     * leave it allocated. */
                    continue;
                }
                cross++;
                if (chkdsk_can_write(ctx)) {
                    bitmap_clear_bit(ctx->volume_bitmap, cluster);
                    fixed++;
                }
            } else if (!vol_set && cmp_set) {
                lost++;
                if (chkdsk_can_write(ctx)) {
                    bitmap_set_bit(ctx->volume_bitmap, cluster);
                    fixed++;
                }
            }
        }
    }

    if (lost || cross) {
        linchkdsk_warning(ctx, "  Bitmap mismatches: %lu unmarked-in-$Bitmap, "
                          "%lu allocated-but-unmapped%s",
                          lost, cross,
                          ctx->bitmap_compute_complete ? "" : " (clearing disabled)");
    } else {
        linchkdsk_info(ctx, "  $Bitmap consistent with attribute allocations");
    }

    if (chkdsk_can_write(ctx) && fixed > 0) {
        if (bitmap_write_volume(ctx) == 0)
            linchkdsk_info(ctx, "  Corrected $Bitmap written (%lu bits)", fixed);
    }

    return (lost || cross) ? -1 : 0;
}

/* ============================================================
 * Bitmap helper functions
 * ============================================================ */
void bitmap_set_bit(uint8_t *bmp, uint64_t bit)
{
    bmp[bit >> 3] |= (1 << (bit & 7));
}

void bitmap_clear_bit(uint8_t *bmp, uint64_t bit)
{
    bmp[bit >> 3] &= ~(1 << (bit & 7));
}

bool bitmap_test_bit(const uint8_t *bmp, uint64_t bit)
{
    return (bmp[bit >> 3] & (1 << (bit & 7))) != 0;
}

/* ============================================================
 * Find free clusters (for allocation)
 * ============================================================ */
int bitmap_find_free(linchkdsk_ctx_t *ctx, uint64_t count, uint64_t *start_lcn)
{
    if (!ctx->volume_bitmap) return -1;
    
    uint64_t found = 0;
    uint64_t start = 0;
    
    for (uint64_t i = 0; i < ctx->bitmap_size_bits; i++) {
        if (!bitmap_test_bit(ctx->volume_bitmap, i)) {
            if (found == 0) start = i;
            found++;
            if (found == count) {
                *start_lcn = start;
                return 0;
            }
        } else {
            found = 0;
        }
    }
    return -1;
}

/* ============================================================
 * Mark clusters as bad (add to $BadClus and $Bitmap)
 * ============================================================ */
int bitmap_mark_bad(linchkdsk_ctx_t *ctx, uint64_t lcn, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        uint64_t cluster = lcn + i;
        if (cluster >= ctx->bitmap_size_bits) break;
        
        /* Mark in the in-memory volume bitmap; it is flushed by
         * bitmap_write_volume() at the end of the run. */
        if (ctx->volume_bitmap)
            bitmap_set_bit(ctx->volume_bitmap, cluster);
        
        /* Add to bad clusters list */
        if (ctx->bad_cluster_count >= ctx->bad_cluster_capacity) {
            ctx->bad_cluster_capacity *= 2;
            ctx->bad_clusters = xrealloc(ctx->bad_clusters, 
                                          ctx->bad_cluster_capacity * sizeof(uint64_t));
        }
        ctx->bad_clusters[ctx->bad_cluster_count++] = cluster;
    }
    
    ctx->bad_clusters_found += count;
    return 0;
}