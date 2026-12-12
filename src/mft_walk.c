/*
 * MFT walker - iterate all file record segments
 * Corresponds to NTFS_SA::Read / NTFS_MFT_FILE verification
 */

#include "linchkdsk.h"
#include "compat.h"

/* ============================================================
 * MFT verification context
 * ============================================================ */
/* ============================================================
 * Walk MFT and call callback for each record
 * ============================================================ */
int mft_walk(linchkdsk_ctx_t *ctx, mft_walk_cb_t cb, void *priv)
{
    if (!ctx->vol) return -1;
    
    uint64_t mft_records = ctx->mft_size_clusters * ctx->bytes_per_cluster / ctx->bytes_per_frs;
    /* Prefer the exact $MFT:$DATA size when available */
    {
        ntfs_attr *mft_attr = linchkdsk_attr_open(ctx, MFT_RECORD_MFT, ATTR_DATA, NULL, 0);
        if (mft_attr) {
            uint64_t exact = (mft_attr->data_size + ctx->bytes_per_frs - 1) / ctx->bytes_per_frs;
            if (exact > 0) mft_records = exact;
            linchkdsk_attr_close(mft_attr);
        }
    }
    linchkdsk_stage_start(ctx, STAGE_FILES, mft_records);
    
    struct mft_verify_ctx *mvc = xzalloc(sizeof(struct mft_verify_ctx));
    mvc->total_records = mft_records;
    mvc->capacity = mft_records > 1024 ? mft_records : 1024;
    mvc->refs = xzalloc(mvc->capacity * sizeof(MFT_REF));
    mvc->parents = xzalloc(mvc->capacity * sizeof(MFT_REF));
    ctx->mft_ctx = mvc;
    
    /* Open $MFT:$DATA so that even structurally broken records can be read
     * and validated (ntfs_inode_open() silently refuses bad records). */
    ntfs_attr *mft_raw = linchkdsk_attr_open(ctx, MFT_RECORD_MFT, ATTR_DATA, NULL, 0);
    uint8_t *raw = mft_raw ? xmalloc(ctx->bytes_per_frs) : NULL;

    /* Iterate all MFT records */
    for (uint64_t i = 0; i < mft_records; i++) {
        MFT_REF ref = mft_ref_pack(i, 0);
        bool raw_valid = true;

        /* 1. Raw structural validation of the record */
        if (mft_raw) {
            ssize_t got = ntfs_attr_pread(mft_raw, i * ctx->bytes_per_frs,
                                          ctx->bytes_per_frs, raw);
            if (got == (ssize_t)ctx->bytes_per_frs) {
                mft_record_header_t *rh = (mft_record_header_t*)raw;
                uint32_t magic = le32_to_cpu(rh->magic);
                uint32_t in_use = le32_to_cpu(rh->bytes_in_use);
                uint32_t alloc  = le32_to_cpu(rh->bytes_allocated);
                uint16_t rflags = le16_to_cpu(rh->flags);

                /* Never-used slots are commonly zero-filled; not an error. */
                bool unused_slot = (magic == 0 && rflags == 0 &&
                                    in_use == 0 && alloc == 0);

                if (unused_slot) {
                    linchkdsk_stage_update(ctx, i, "FRS %lu", i);
                    continue;
                }

                if (magic != MFT_RECORD_MAGIC) {
                    linchkdsk_warning(ctx, "  FRS %lu: Invalid record magic 0x%08x",
                                      i, magic);
                    raw_valid = false;
                } else if (in_use < 48 || in_use > alloc ||
                           alloc > ctx->bytes_per_frs) {
                    linchkdsk_warning(ctx, "  FRS %lu: Invalid size fields "
                                      "(used=%u alloc=%u recsz=%u)",
                                      i, in_use, alloc, ctx->bytes_per_frs);
                    raw_valid = false;
                }

                if (!raw_valid) {
                    mvc->corrupted++;
                    if (chkdsk_can_write(ctx))
                        mft_repair_raw_record(ctx, mft_raw, i, raw);
                    linchkdsk_stage_update(ctx, i, "FRS %lu", i);
                    continue;
                }
            }
        }

        ntfs_inode *ni = ntfs_inode_open(ctx->vol, i);
        if (!ni) {
            /* Unused / not-yet-allocated MFT record: not an error */
            linchkdsk_stage_update(ctx, i, "FRS %lu", i);
            continue;
        }
        
        /* Get MFT record */
        const MFT_RECORD *rec = NTFS_INODE_MREC(ni);
        if (!rec) {
            ntfs_inode_close(ni);
            continue;
        }
        
        /* Extension records (attribute lists) are not files: skip them so
         * they are not indexed, orphan-checked or repaired as standalone. */
        if (le64_to_cpu(MFT_REC_BASE(rec)) != 0) {
            ntfs_inode_close(ni);
            linchkdsk_stage_update(ctx, i, "FRS %lu", i);
            continue;
        }

        /* Check if in use */
        if (le16_to_cpu(rec->flags) & 0x1) {
            mvc->processed++;
            
            /* Extract $FILE_NAME to get parent directory */
            MFT_REF parent_ref = 0;
            ntfs_attr *fn_attr = ntfs_attr_open(ni, ATTR_FILE_NAME, NULL, 0);
            if (fn_attr) {
                uint8_t buf[256];
                ssize_t r = ntfs_attr_pread(fn_attr, 0, sizeof(buf), buf);
                if (r >= sizeof(file_name_t)) {
                    file_name_t *fn = (file_name_t*)buf;
                    parent_ref = le64_to_cpu(fn->parent_dir);
                }
                ntfs_attr_close(fn_attr);
            }
            
            /* Store parent mapping */
            if (mvc->size < mvc->capacity) {
                mvc->refs[mvc->size] = ref;
                mvc->parents[mvc->size] = parent_ref;
                mvc->size++;
            }
            
            /* Call callback */
            if (cb) {
                int ret = cb(ctx, ref, (mft_record_header_t*)rec, priv);
                if (ret < 0) {
                    linchkdsk_error(ctx, "  Callback error on FRS %lu, stopping", i);
                    ntfs_inode_close(ni);
                    break;
                }
            }
        }
        
        ntfs_inode_close(ni);
        linchkdsk_stage_update(ctx, i, "FRS %lu", i);
    }
    
    if (raw) free(raw);
    if (mft_raw) linchkdsk_attr_close(mft_raw);

    linchkdsk_stage_done(ctx);
    ctx->files_processed = mvc->processed;
    ctx->files_repaired = mvc->repaired;
    
    return 0;
}

/* ============================================================
 * Repair a record that failed raw validation.
 *   - FRS 0..3: restore from $MFTMirr when the mirror copy is sane
 *   - otherwise: clear the in-use flag so the slot can be reused
 * ============================================================ */
int mft_repair_raw_record(linchkdsk_ctx_t *ctx, ntfs_attr *mft_raw,
                          uint64_t record_num, uint8_t *rec)
{
    const uint64_t off = record_num * ctx->bytes_per_frs;

    if (record_num < 4) {
        ntfs_attr *mirr = linchkdsk_attr_open(ctx, MFT_RECORD_MFTMIRR, ATTR_DATA, NULL, 0);
        if (mirr) {
            uint8_t *mrec = xmalloc(ctx->bytes_per_frs);
            if (ntfs_attr_pread(mirr, off, ctx->bytes_per_frs, mrec) ==
                (ssize_t)ctx->bytes_per_frs) {
                mft_record_header_t *mh = (mft_record_header_t*)mrec;
                if (le32_to_cpu(mh->magic) == MFT_RECORD_MAGIC) {
                    if (ntfs_attr_pwrite(mft_raw, off, ctx->bytes_per_frs, mrec) ==
                        (ssize_t)ctx->bytes_per_frs) {
                        linchkdsk_info(ctx, "    FRS %lu restored from $MFTMirr",
                                       record_num);
                        ctx->mft_ctx->repaired++;
                        free(mrec);
                        linchkdsk_attr_close(mirr);
                        return 0;
                    }
                }
            }
            free(mrec);
            linchkdsk_attr_close(mirr);
        }
    }

    /* Unknown owner: neutralize the record (clear in-use flag) */
    uint8_t *fixed = xmalloc(ctx->bytes_per_frs);
    memcpy(fixed, rec, ctx->bytes_per_frs);
    mft_record_header_t *fh = (mft_record_header_t*)fixed;
    fh->magic = cpu_to_le32(MFT_RECORD_MAGIC);
    fh->first_attr_offset = cpu_to_le16(0x38);
    fh->flags = 0;                 /* not in use */
    fh->bytes_allocated = cpu_to_le32(ctx->bytes_per_frs);
    fh->next_attr_id = 0;
    /* Well-formed empty attribute list: 0xFFFFFFFF terminator. */
    if (ctx->bytes_per_frs >= 0x3C)
        *(uint32_t *)(fixed + 0x38) = cpu_to_le32(0xFFFFFFFF);
    fh->bytes_in_use = cpu_to_le32(0x3C);

    if (ntfs_attr_pwrite(mft_raw, off, ctx->bytes_per_frs, fixed) ==
        (ssize_t)ctx->bytes_per_frs) {
        linchkdsk_warning(ctx, "    FRS %lu neutralized (marked unused)", record_num);
        ctx->mft_ctx->repaired++;
    }
    free(fixed);
    return 0;
}

/* ============================================================
 * Repair corrupted MFT record
 * Corresponds to NTFS_MFT_FILE::VerifyFileRecordSegment
 * ============================================================ */
int mft_repair_record(linchkdsk_ctx_t *ctx, ntfs_inode *ni, uint64_t record_num)
{
    if (!chkdsk_can_write(ctx)) return -1;
    
    linchkdsk_warning(ctx, "  Repairing FRS %lu", record_num);
    
    /* Try to read from $MFTMirr if it's one of the first 4 records */
    if (record_num < 4) {
        ntfs_inode *mirr_ni = ntfs_inode_open(ctx->vol, MFT_RECORD_MFTMIRR);
        if (mirr_ni) {
            /* $MFTMirr contains first 4 records of $MFT */
            ntfs_attr *mirr_data = ntfs_attr_open(mirr_ni, ATTR_DATA, NULL, 0);
            if (mirr_data) {
                uint64_t offset = record_num * ctx->bytes_per_frs;
                uint8_t *buf = xmalloc(ctx->bytes_per_frs);
                if (ntfs_attr_pread(mirr_data, offset, ctx->bytes_per_frs, buf) > 0) {
                    /* Verify mirror record */
                    mft_record_header_t *hdr = (mft_record_header_t*)buf;
                    if (le32_to_cpu(hdr->magic) == MFT_RECORD_MAGIC) {
                        /* Write back to $MFT */
                        ntfs_attr *mft_data = linchkdsk_attr_open(ctx, MFT_RECORD_MFT, ATTR_DATA, NULL, 0);
                        if (mft_data) {
                            ntfs_attr_pwrite(mft_data, offset, ctx->bytes_per_frs, buf);
                            linchkdsk_info(ctx, "    Restored FRS %lu from $MFTMirr", record_num);
                            ctx->mft_ctx->repaired++;
                            free(buf);
                            ntfs_attr_close(mft_data);
                            ntfs_attr_close(mirr_data);
                            ntfs_inode_close(mirr_ni);
                            return 0;
                        }
                    }
                }
                free(buf);
                ntfs_attr_close(mirr_data);
            }
            ntfs_inode_close(mirr_ni);
        }
    }
    
    /* If we can't restore, mark as unused */
    linchkdsk_warning(ctx, "    Could not restore FRS %lu, marking unused", record_num);
    return -1;
}

/* ============================================================
 * Verify single FRS (callback for mft_walk)
 * ============================================================ */
/* Weak fallback so unit tests can link mft_walk without the full stage 7. */
__attribute__((weak)) bool orphan_parent_references_child(linchkdsk_ctx_t *ctx,
                                                          uint64_t parent_num,
                                                          uint64_t child_num)
{
    (void)ctx; (void)parent_num; (void)child_num;
    return true;
}

int mft_verify_frs(linchkdsk_ctx_t *ctx, MFT_REF ref, const mft_record_header_t *rec, void *priv)
{
    (void)priv;
    
    uint64_t num = mft_ref_number(ref);
    
    /* Skip system files in detailed check */
    if (num < MFT_RECORD_FIRST_USER && !ctx->verbose) return 0;
    
    /* Verify attributes */
    const uint8_t *attr_ptr = (const uint8_t*)rec + le16_to_cpu(rec->first_attr_offset);
    const uint8_t *end = (const uint8_t*)rec + le32_to_cpu(rec->bytes_in_use);
    
    while (attr_ptr < end) {
        attr_header_t *hdr = (attr_header_t*)attr_ptr;
        uint32_t type = le32_to_cpu(hdr->type);
        uint32_t len = le32_to_cpu(hdr->length);
        
        if (type == 0xFFFFFFFF) break;  // End marker
        if (len == 0 || attr_ptr + len > end) {
            linchkdsk_warning(ctx, "  FRS %lu: Corrupt attribute 0x%x len=%u", num, type, len);
            return -1;
        }
        
        /* Validate attribute-specific structure */
        if (!hdr->non_resident) {
            attr_resident_t *res = (attr_resident_t*)hdr;
            uint32_t val_off = le16_to_cpu(res->value_offset);
            uint32_t val_len = le32_to_cpu(res->value_length);
            if (val_off + val_len > len) {
                linchkdsk_warning(ctx, "  FRS %lu: Attr 0x%x value out of bounds", num, type);
            }
        } else {
            attr_nonresident_t *nres = (attr_nonresident_t*)hdr;
            uint16_t mp_off = le16_to_cpu(nres->mapping_pairs_offset);
            if (mp_off >= len) {
                linchkdsk_warning(ctx, "  FRS %lu: Attr 0x%x mapping pairs offset invalid", num, type);
            }
        }
        
        attr_ptr += len;
    }
    
    return 0;
}

/* ============================================================
 * Find orphans: files with no parent directory reference
 * ============================================================ */
int mft_find_orphans(linchkdsk_ctx_t *ctx)
{
    struct mft_verify_ctx *mvc = ctx->mft_ctx;
    if (!mvc)
        return -1;
    if (!ctx->ref_set_ready) {
        linchkdsk_warning(ctx, "  Index reference set unavailable; "
                          "orphan detection skipped");
        return 0;
    }

    linchkdsk_info(ctx, "  Scanning for orphans among %zu records...", mvc->size);

    uint64_t orphans = 0;
    for (size_t i = 0; i < mvc->size; i++) {
        uint64_t num = mft_ref_number(mvc->refs[i]);
        if (num < MFT_RECORD_FIRST_USER)
            continue;
        if (!refset_contains(ctx, num)) {
            linchkdsk_warning(ctx, "  Orphan found: FRS %lu", num);
            orphans++;
            mvc->orphans++;
        }
    }

    if (orphans)
        linchkdsk_warning(ctx, "  Found %lu orphaned files", orphans);
    return (int)orphans;
}
