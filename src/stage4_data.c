/*
 * Stage 4: Verify file data (/r option)
 */

#include "linchkdsk.h"
#include "compat.h"

/* ============================================================
 * Stage 4: Bad cluster scan on allocated clusters
 * ============================================================ */
int stage4_verify_data(linchkdsk_ctx_t *ctx)
{
    ctx->current_stage = STAGE_DATA;
    if (ctx->fix_level < CHKDSK_LEVEL_R_FIX && !ctx->bad_clusters_only) {
        linchkdsk_info(ctx, "Stage 4: Skipped (requires /r or /b)");
        return 0;
    }
    
    linchkdsk_info(ctx, "Stage 4: Scanning allocated clusters for bad sectors...");
    
    int ret = badclus_scan_allocated(ctx);

    if (chkdsk_can_write(ctx) && ctx->bad_cluster_count > 0) {
        linchkdsk_info(ctx, "  Attempting relocation of %lu bad clusters...",
                       ctx->bad_cluster_count);
        size_t kept = 0;
        for (size_t i = 0; i < ctx->bad_cluster_count; i++) {
            uint64_t lcn = ctx->bad_clusters[i];
            if (badclus_relocate(ctx, lcn) == 0)
                ctx->bad_clusters_recovered++;
            else
                ctx->bad_clusters[kept++] = lcn;
        }
        ctx->bad_cluster_count = kept;

        if (ctx->bad_cluster_count > 0)
            badclus_update_file(ctx);
    }

    return ret;
}