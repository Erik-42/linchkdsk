/*
 * Stage 5: Verify free space (/r option)
 */

#include "linchkdsk.h"
#include "compat.h"

/* ============================================================
 * Stage 5: Bad cluster scan on free clusters
 * ============================================================ */
int stage5_verify_free(linchkdsk_ctx_t *ctx)
{
    ctx->current_stage = STAGE_FREE;
    if (ctx->fix_level < CHKDSK_LEVEL_R_FIX) {
        linchkdsk_info(ctx, "Stage 5: Skipped (requires /r)");
        return 0;
    }
    
    linchkdsk_info(ctx, "Stage 5: Scanning free clusters for bad sectors...");
    
    return badclus_scan_free(ctx);
}