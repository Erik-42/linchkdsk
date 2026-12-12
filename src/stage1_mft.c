/*
 * Stage 1: Verify Files (MFT)
 * Corresponds to NTFS_SA::Read (standard) / NTFS_SA::Fixup (aggressive)
 */

#include "linchkdsk.h"
#include "compat.h"

/* ============================================================
 * Stage 1: Verify all files in MFT
 * ============================================================ */
int stage1_verify_files(linchkdsk_ctx_t *ctx)
{
    ctx->current_stage = STAGE_FILES;
    if (ctx->fix_level == CHKDSK_LEVEL_READONLY && !ctx->verbose) {
        linchkdsk_info(ctx, "Stage 1: Verifying files (read-only)...");
    } else {
        linchkdsk_info(ctx, "Stage 1: Verifying files...");
    }

    /* Walk MFT and verify each record */
    int ret = mft_walk(ctx, mft_verify_frs, NULL);
    
    linchkdsk_info(ctx, "Stage 1 complete: %lu files processed, %lu repaired, %lu orphans",
                   ctx->files_processed, ctx->files_repaired, ctx->orphans_recovered);
    
    return ret;
}

/* ============================================================
 * Stage 1 callback: verify FRS attributes in detail
 * ============================================================ */
int stage1_verify_callback(linchkdsk_ctx_t *ctx, MFT_REF ref, 
                           const mft_record_header_t *rec, void *priv)
{
    (void)priv;
    uint64_t num = mft_ref_number(ref);
    
    /* For aggressive repair (/r), also verify file data */
    if (ctx->fix_level >= CHKDSK_LEVEL_R_FIX) {
        /* Verify $DATA attribute clusters */
        ntfs_inode *ni = ntfs_inode_open(ctx->vol, num);
        if (ni) {
            ntfs_attr *data = ntfs_attr_open(ni, ATTR_DATA, NULL, 0);
            if (data && NTFS_ATTR_IS_NONRES(data)) {
                /* Check each run in runlist */
                verify_data_runs(ctx, ni, data);
            }
            if (data) ntfs_attr_close(data);
            ntfs_inode_close(ni);
        }
    }
    
    return 0;
}

/* ============================================================
 * Verify data runs (cluster chains) for a file
 * ============================================================ */
void verify_data_runs(linchkdsk_ctx_t *ctx, ntfs_inode *ni, ntfs_attr *data)
{
    /* Parse runlist from mapping pairs */
    /* TODO: Full runlist parsing and cluster verification */
    (void)ctx; (void)ni; (void)data;
}