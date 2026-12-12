/*
 * Main chkdsk orchestration - runs all stages in order
 */

#include "linchkdsk.h"
#include "compat.h"
#include <unistd.h>
#include <sys/wait.h>

/* Run the reference NTFS journal replayer (ntfsrecover) on the device.
 * The volume must be released first (unmounted, fds closed). */
static int delegate_replay(linchkdsk_ctx_t *ctx)
{
    if (ctx->vol) {
        ntfs_umount(ctx->vol, false);
        ctx->vol = NULL;
    }
    if (ctx->scan_fd >= 0) { close(ctx->scan_fd); ctx->scan_fd = -1; }
    if (ctx->device_fd >= 0) { close(ctx->device_fd); ctx->device_fd = -1; }

    linchkdsk_info(ctx, "  Delegating journal replay to ntfsrecover...");
    pid_t pid = fork();
    if (pid == 0) {
        if (ctx->undo_transactions) {
            char n[16];
            snprintf(n, sizeof(n), "%u", ctx->undo_transactions);
            execl("/usr/bin/ntfsrecover", "ntfsrecover", "-u", n,
                  ctx->device_path, NULL);
        } else {
            execl("/usr/bin/ntfsrecover", "ntfsrecover",
                  ctx->device_path, NULL);
        }
        _exit(127);
    }
    int st = 0;
    bool ok = (pid > 0) && (waitpid(pid, &st, 0) == pid) &&
              WIFEXITED(st) && WEXITSTATUS(st) == 0;
    if (!ok) {
        linchkdsk_warning(ctx, "  ntfsrecover unavailable/failed "
                          "(status 0x%x); using built-in replay", st);
        if (linchkdsk_open_volume(ctx) != 0 || linchkdsk_read_bpb(ctx) != 0)
            return -1;
        stage0_init(ctx);
        return -1;
    }

    /* Re-open the volume and re-initialise structures after replay. */
    if (linchkdsk_open_volume(ctx) != 0 || linchkdsk_read_bpb(ctx) != 0)
        return -1;
    return stage0_init(ctx);
}

/* ============================================================
 * Run all chkdsk stages based on fix level
 * ============================================================ */
int linchkdsk_run(linchkdsk_ctx_t *ctx)
{
    int ret = 0;
    
    linchkdsk_info(ctx, "Starting NTFS check/repair (fix level %d)", ctx->fix_level);
    
    /* Stage 0: Always run - initialize structures */
    ret = stage0_init(ctx);
    if (ret < 0) return ret;
    
    /* Journal replay first: a dirty journal must be replayed before any
     * verification/repair. Delegate to the reference implementation. */
    if (ctx->allow_log_replay && !getenv("LINCHKDSK_BUILTIN_REPLAY") &&
        ctx->logfile_ctx && !ctx->logfile_ctx->clean) {
        if (delegate_replay(ctx) == 0)
            ctx->journal_replayed = true;
        else
            linchkdsk_warning(ctx, "  Journal replay failed; continuing "
                              "read-only");
    }

    /* Stage 1: Verify files (MFT) - always run */
    ret = stage1_verify_files(ctx);
    if (ret < 0) return ret;
    
    /* Stage 2: Verify indexes - skip if /i */
    if (!ctx->skip_index_check) {
        ret = stage2_verify_indexes(ctx);
        if (ret < 0) return ret;
    }
    
    /* Stage 3: Verify security descriptors */
    ret = stage3_verify_security(ctx);
    if (ret < 0) return ret;
    
    /* Stage 6: $LogFile analysis/replay. Always run so a dirty journal is
     * reported even in read-only mode. On failure, force read-only for the
     * rest of the run: repairing on top of an unreplayed journal is unsafe. */
    ret = stage6_logfile_replay(ctx);
    if (ret < 0)
        ctx->volume_readonly = true;
    
    /* Stage 4: Verify file data - only with /r */
    if (ctx->fix_level >= CHKDSK_LEVEL_R_FIX || ctx->bad_clusters_only) {
        ret = stage4_verify_data(ctx);
        if (ret < 0) return ret;
    }
    
    /* Stage 5: Verify free space - only with /r */
    if (ctx->fix_level >= CHKDSK_LEVEL_R_FIX) {
        ret = stage5_verify_free(ctx);
        if (ret < 0) return ret;
    }
    
    /* Stage 7: Orphan recovery - run if fixing */
    if (ctx->fix_level >= CHKDSK_LEVEL_FIX) {
        ret = stage7_orphan_recovery(ctx);
        if (ret < 0) return ret;
    }
    
    /* Final: recompute the allocation map from every attribute runlist,
     * then reconcile. Bad clusters are never cleared by the reconcile step. */
    if (chkdsk_can_write(ctx)) {
        linchkdsk_info(ctx, "Final: recomputing allocation map from MFT...");
        if (bitmap_compute_from_mft(ctx) == 0)
            bitmap_reconcile(ctx);

        if (ctx->bad_cluster_count > 0) {
            /* Re-assert bad-cluster bits, then flush. */
            for (size_t i = 0; i < ctx->bad_cluster_count; i++) {
                bitmap_set_bit(ctx->volume_bitmap, ctx->bad_clusters[i]);
            }
            if (bitmap_write_volume(ctx) == 0)
                linchkdsk_info(ctx, "Bad clusters recorded as allocated in $Bitmap");
            badclus_update_file(ctx);
        }
    }
    
    linchkdsk_info(ctx, "CHKDSK completed successfully");
    return 0;
}