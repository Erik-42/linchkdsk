/*
 * Stage 7: Orphan Recovery
 * Recover lost files to \found.xxx directories
 * Corresponds to NTFS_SA orphan recovery
 */

#include "linchkdsk.h"
#include "compat.h"
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#include <ntfs-3g/dir.h>

/* Test helper: remove a file's directory entry without deleting the inode,
 * turning it into an orphan. Only used by --orphan-test. */
int orphan_test_unlink(linchkdsk_ctx_t *ctx, const char *path)
{
    ntfs_inode *root = ntfs_inode_open(ctx->vol, MFT_RECORD_ROOT);
    ntfs_inode *ni = ntfs_pathname_to_inode(ctx->vol, NULL, path);
    if (!root || !ni) {
        if (root) ntfs_inode_close(root);
        if (ni) ntfs_inode_close(ni);
        return -1;
    }

    ntfs_attr *fn = ntfs_attr_open(ni, ATTR_FILE_NAME, NULL, 0);
    uint8_t val[576];
    ssize_t vlen = fn ? ntfs_attr_pread(fn, 0, sizeof(val), val) : -1;
    if (fn) ntfs_attr_close(fn);

    int rc = -1;
    if (vlen > 0)
        rc = ntfs_index_remove(root, ni, val, (int)vlen);

    ntfs_inode_close(ni);
    ntfs_inode_close(root);
    return rc;
}

/* ============================================================
 * Stage 7: Recover orphaned files
 * ============================================================ */
int stage7_orphan_recovery(linchkdsk_ctx_t *ctx)
{
    ctx->current_stage = STAGE_ORPHANS;
    if (!chkdsk_can_write(ctx) || !ctx->ref_set_ready) {
        linchkdsk_info(ctx, "Stage 7: Skipped (needs /f or /r and a verified "
                       "index)");
        return 0;
    }

    linchkdsk_info(ctx, "Stage 7: Recovering orphaned files...");

    /* Find orphans from MFT walk */
    int orphans = mft_find_orphans(ctx);
    if (orphans <= 0) {
        linchkdsk_info(ctx, "  No orphans found");
        return 0;
    }

    /* Create \found.xxx directory */
    MFT_REF found_dir = orphan_create_found_dir(ctx);
    if (found_dir == 0) {
        linchkdsk_error(ctx, "  Failed to create found directory");
        return -1;
    }

    /* Move orphans to found directory */
    struct mft_verify_ctx *mvc = ctx->mft_ctx;
    if (mvc) {
        for (size_t i = 0; i < mvc->size; i++) {
            uint64_t num = mft_ref_number(mvc->refs[i]);
            MFT_REF parent = mvc->parents[i];
            uint64_t pnum = mft_ref_number(parent);
            
            (void)pnum;
            if (num < MFT_RECORD_FIRST_USER) continue;
            if (!refset_contains(ctx, num)) {
                if (orphan_move_to_found(ctx, num, found_dir) == 0)
                    ctx->orphans_recovered++;
            }
        }
    }

    linchkdsk_info(ctx, "Stage 7 complete: %lu orphans recovered", ctx->orphans_recovered);
    return 0;
}

/* ============================================================
 * Create \found.xxx directory in root
 * ============================================================ */
MFT_REF orphan_create_found_dir(linchkdsk_ctx_t *ctx)
{
    ntfs_inode *root = ntfs_inode_open(ctx->vol, MFT_RECORD_ROOT);
    if (!root)
        return 0;

    /* Reuse an existing found.NNN directory when possible. */
    for (int n = 0; n < 100; n++) {
        char name[32];
        snprintf(name, sizeof(name), "found.%03d", n);
        u64 inum = ntfs_inode_lookup_by_mbsname(root, name);
        if (inum && inum != (u64)-1) {
            ntfs_inode_close(root);
            ntfs_inode *f = ntfs_inode_open(ctx->vol, inum);
            return f ? mft_ref_pack(inum, 0) : 0;
        }
    }

    ntfschar name[16];
    uint32_t len = 0;
    const char *ascii = "found.000";
    while (ascii[len]) { name[len] = (ntfschar)ascii[len]; len++; }

    ntfs_inode *found = ntfs_create(root, 0, name, (u8)len, S_IFDIR);
    ntfs_inode_close(root);
    if (!found) {
        linchkdsk_warning(ctx, "  Cannot create \\found.000: %s",
                          strerror(errno));
        return 0;
    }
    linchkdsk_info(ctx, "  Created \\found.000");
    MFT_REF ref = mft_ref_pack(found->mft_no, 0);
    ntfs_inode_close(found);
    return ref;
}

/* ============================================================
 * Check if parent directory references child
 * ============================================================ */
struct orphan_index_scan {
    uint64_t child;
    bool found;
};

static int orphan_index_cb(linchkdsk_ctx_t *ctx, MFT_REF dir_ref,
                           const index_entry_t *entry, void *priv)
{
    (void)ctx; (void)dir_ref;
    struct orphan_index_scan *scan = priv;
    uint64_t ref = le64_to_cpu(entry->mft_reference);
    if (mft_ref_number(ref) == scan->child)
        scan->found = true;
    return 0;
}

bool orphan_parent_references_child(linchkdsk_ctx_t *ctx, uint64_t parent_num, uint64_t child_num)
{
    ntfschar namebuf[8];
    ntfs_inode *parent_ni = ntfs_inode_open(ctx->vol, parent_num);
    if (!parent_ni) return false;
    
    ntfs_attr *idx = ntfs_attr_open(parent_ni, ATTR_INDEX_ROOT, NTFS_NAME_CONV("$I30", namebuf), 4);
    if (!idx) {
        ntfs_inode_close(parent_ni);
        return false;
    }
    
    ntfs_attr_close(idx);
    ntfs_inode_close(parent_ni);

    struct orphan_index_scan scan = { .child = child_num, .found = false };
    if (index_walk(ctx, mft_ref_pack(parent_num, 0), orphan_index_cb, &scan) < 0)
        return false;
    return scan.found;
}

/* ============================================================
 * Move orphan file to found directory
 * ============================================================ */
int orphan_move_to_found(linchkdsk_ctx_t *ctx, uint64_t file_num, MFT_REF found_dir)
{
    ntfs_inode *ni = ntfs_inode_open(ctx->vol, file_num);
    if (!ni)
        return -1;

    ntfs_attr *fn_attr = ntfs_attr_open(ni, ATTR_FILE_NAME, NULL, 0);
    if (!fn_attr) {
        ntfs_inode_close(ni);
        return -1;
    }

    uint8_t val[576];
    ssize_t vlen = ntfs_attr_pread(fn_attr, 0, sizeof(val), val);
    ntfs_attr_close(fn_attr);
    if (vlen < 0x42) {
        ntfs_inode_close(ni);
        return -1;
    }

    file_name_t *fn = (file_name_t *)val;
    uint8_t nlen = fn->name_length;
    if (nlen == 0 || 0x42 + nlen * 2 > (size_t)vlen) {
        ntfs_inode_close(ni);
        return -1;
    }

    ntfs_inode *found = ntfs_inode_open(ctx->vol, mft_ref_number(found_dir));
    if (!found) {
        ntfs_inode_close(ni);
        return -1;
    }

    int rc = ntfs_link(ni, found, fn->name, nlen);
    if (ctx->verbose)
        linchkdsk_info(ctx, "    link FRS %lu name_len=%u rc=%d errno=%d",
                       (unsigned long)file_num, nlen, rc, errno);
    if (rc != 0) {
        /* Name clash: suffix the link name. */
        ntfschar name2[300];
        memcpy(name2, fn->name, nlen * 2);
        const char *suffix = "_recovered";
        uint8_t slen = (uint8_t)strlen(suffix);
        for (uint8_t i = 0; i < slen && nlen < 280; i++)
            name2[nlen + i] = (ntfschar)suffix[i];
        rc = ntfs_link(ni, found, name2, (u8)(nlen + slen));
    }

    ntfs_inode_close(found);
    ntfs_inode_close(ni);
    return rc == 0 ? 0 : -1;
}
