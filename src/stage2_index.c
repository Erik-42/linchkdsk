/*
 * Stage 2: Verify Indexes (B-trees)
 * Corresponds to NTFS_INDEX_TREE::Check/VerifyIndex
 */

#include "linchkdsk.h"
#include "compat.h"

/* ============================================================
 * Stage 2: Verify all directory indexes
 * ============================================================ */
int stage2_verify_indexes(linchkdsk_ctx_t *ctx)
{
    ctx->current_stage = STAGE_INDEXES;
    if (ctx->skip_index_check) {
        linchkdsk_info(ctx, "Stage 2: Skipping index verification (/i)");
        return 0;
    }

    /* A dirty journal means index state may include uncommitted changes.
     * Verifying it without replay produces false positives, so skip. */
    if (ctx->logfile_ctx && !ctx->logfile_ctx->clean &&
        !ctx->journal_replayed) {
        linchkdsk_warning(ctx, "Stage 2: $LogFile is dirty and not replayed; "
                          "index verification skipped");
        return 0;
    }

    linchkdsk_info(ctx, "Stage 2: Verifying indexes...");

    /* Walk MFT to find all directories */
    struct mft_verify_ctx *mvc = ctx->mft_ctx;
    if (!mvc) {
        linchkdsk_warning(ctx, "  No MFT context, skipping index check");
        return 0;
    }

    if (refset_init(ctx, mvc->size) != 0) {
        linchkdsk_warning(ctx, "  Cannot allocate index reference set");
        return -1;
    }

    linchkdsk_stage_start(ctx, STAGE_INDEXES, mvc->size);
    
    uint64_t indexes_checked = 0;
    uint64_t indexes_repaired = 0;
    
    for (size_t i = 0; i < mvc->size; i++) {
        uint64_t num = mft_ref_number(mvc->refs[i]);
        
        /* Check if this is a directory */
        ntfs_inode *ni = ntfs_inode_open(ctx->vol, num);
        if (!ni) continue;
        
        if (le16_to_cpu(NTFS_INODE_MREC(ni)->flags) & 0x2) {  // DIRECTORY flag
            indexes_checked++;
            
            /* Verify index */
            int ret = index_walk(ctx, mvc->refs[i], stage2_index_callback, ctx);
            if (ret < 0) {
                if (chkdsk_can_write(ctx)) {
                    if (index_rebuild(ctx, mvc->refs[i]) == 0) {
                        indexes_repaired++;
                        ctx->indexes_repaired++;
                    }
                }
            }
        }
        
        ntfs_inode_close(ni);
        linchkdsk_stage_update(ctx, i, "Dir %lu", num);
    }
    
    ctx->ref_set_ready = true;
    linchkdsk_stage_done(ctx);
    linchkdsk_info(ctx, "Stage 2 complete: %lu indexes checked, %lu repaired",
                   indexes_checked, indexes_repaired);
    
    return 0;
}

/* ============================================================
 * Index verification callback
 * ============================================================ */
int stage2_index_callback(linchkdsk_ctx_t *ctx, MFT_REF dir_ref,
                          const index_entry_t *entry, void *priv)
{
    (void)priv;
    
    /* Verify entry points to valid FRS */
    uint64_t file_ref = le64_to_cpu(entry->mft_reference);
    uint64_t file_num = mft_ref_number(file_ref);
    uint16_t file_seq = mft_ref_sequence(file_ref);
    
    if (file_num == 0) return 0;  // Should not happen
    
    ntfs_inode *ni = ntfs_inode_open(ctx->vol, file_num);
    if (!ni) {
        linchkdsk_warning(ctx, "  Index entry references invalid FRS %lu", file_num);
        if (chkdsk_can_write(ctx)) {
            ntfs_inode *dir_ni = ntfs_inode_open(ctx->vol,
                                                 mft_ref_number(dir_ref));
            if (dir_ni) {
                const uint8_t *key = (const uint8_t *)entry +
                                     sizeof(index_entry_t);
                if (index_remove_dangling(ctx, dir_ni, key,
                                          le16_to_cpu(entry->key_length)) == 0) {
                    linchkdsk_info(ctx, "    Dangling index entry removed");
                    ctx->indexes_repaired++;
                    ntfs_inode_close(dir_ni);
                    return 0;
                }
                ntfs_inode_close(dir_ni);
            }
        }
        ctx->error_count++;
        return 0;
    }
    
    /* A dangling entry points at a record that is no longer in use */
    if (NTFS_INODE_MREC(ni) && !(le16_to_cpu(NTFS_INODE_MREC(ni)->flags) & 0x1)) {
        linchkdsk_warning(ctx, "  Dangling index entry: FRS %lu is not in use", file_num);
        if (chkdsk_can_write(ctx)) {
            ntfs_inode *dir_ni = ntfs_inode_open(ctx->vol,
                                                 mft_ref_number(dir_ref));
            if (dir_ni) {
                const uint8_t *key = (const uint8_t *)entry +
                                     sizeof(index_entry_t);
                if (index_remove_dangling(ctx, dir_ni, key,
                                          le16_to_cpu(entry->key_length)) == 0) {
                    linchkdsk_info(ctx, "    Dangling index entry removed");
                    ctx->indexes_repaired++;
                    ntfs_inode_close(dir_ni);
                    ntfs_inode_close(ni);
                    return 0;
                }
                ntfs_inode_close(dir_ni);
            }
        }
        ctx->error_count++;
        ntfs_inode_close(ni);
        return 0;
    }

    /* A stale entry points at a record number that has since been reused:
     * the sequence stored in the index no longer matches the record. */
    if (NTFS_INODE_MREC(ni) &&
        le16_to_cpu(NTFS_INODE_MREC(ni)->sequence_number) != file_seq) {
        linchkdsk_warning(ctx, "  Stale index entry: FRS %lu sequence %u != %u",
                          file_num, file_seq,
                          le16_to_cpu(NTFS_INODE_MREC(ni)->sequence_number));
        if (chkdsk_can_write(ctx)) {
            ntfs_inode *dir_ni = ntfs_inode_open(ctx->vol,
                                                 mft_ref_number(dir_ref));
            if (dir_ni) {
                const uint8_t *key = (const uint8_t *)entry +
                                     sizeof(index_entry_t);
                if (index_remove_dangling(ctx, dir_ni, key,
                                          le16_to_cpu(entry->key_length)) == 0) {
                    linchkdsk_info(ctx, "    Stale index entry removed");
                    ctx->indexes_repaired++;
                    ntfs_inode_close(dir_ni);
                    ntfs_inode_close(ni);
                    return 0;
                }
                ntfs_inode_close(dir_ni);
            }
        }
        ctx->error_count++;
        ntfs_inode_close(ni);
        return 0;
    }

    /* Only entries that actually resolve to a live record count as
     * references for orphan detection. */
    refset_add(ctx, file_num);
    ntfs_inode_close(ni);
    return 0;
}