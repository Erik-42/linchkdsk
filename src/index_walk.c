/*
 * Index B-tree walker - verify and repair directory indexes
 * Corresponds to NTFS_INDEX_TREE class in untfs.dll
 */

#include "linchkdsk.h"
#include "compat.h"
#include <errno.h>

/* ============================================================
 * Index verification context
 * ============================================================ */
struct index_verify_ctx {
    const char *name;
    uint32_t name_len;
    uint64_t total_indexes;
    uint64_t verified;
    uint64_t corrupted;
    uint64_t rebuilt;
    uint64_t cycles_detected;
};

/* ============================================================
 * Walk index tree (B-tree)
 * ============================================================ */
int index_walk_named(linchkdsk_ctx_t *ctx, MFT_REF dir_ref, const char *index_name,
                     index_walk_cb_t cb, void *priv)
{
    if (!ctx->vol) return -1;
    
    uint64_t dir_num = mft_ref_number(dir_ref);
    ntfschar namebuf[16];
    uint32_t namelen = 0;
    while (index_name[namelen]) { namebuf[namelen] = (ntfschar)index_name[namelen]; namelen++; }
    ntfs_inode *dir_ni = ntfs_inode_open(ctx->vol, dir_num);
    if (!dir_ni) return -1;
    
    /* Open $INDEX_ROOT for $I30 (directory index) */
    ntfs_attr *idx_root = ntfs_attr_open(dir_ni, ATTR_INDEX_ROOT, namebuf, namelen);
    if (!idx_root) {
        ntfs_inode_close(dir_ni);
        return -1;
    }
    
    struct index_verify_ctx *ivc = xzalloc(sizeof(struct index_verify_ctx));
    ivc->total_indexes = 1;
    ivc->name = index_name;
    ivc->name_len = namelen;
    
    /* Verify index root */
    int ret = index_verify_node(ctx, dir_ni, idx_root, ivc, cb, priv, 0);
    
    ntfs_attr_close(idx_root);
    ntfs_inode_close(dir_ni);
    free(ivc);
    
    return ret;
}

/* ============================================================
 * Verify index node (recursive for B-tree)
 * ============================================================ */
int index_verify_node(linchkdsk_ctx_t *ctx, ntfs_inode *dir_ni, ntfs_attr *idx_attr,
                       struct index_verify_ctx *ivc, index_walk_cb_t cb, void *priv, int depth)
{
    if (depth > 100) {
        linchkdsk_error(ctx, "  Index tree depth exceeded (cycle?)");
        ivc->cycles_detected++;
        return -1;
    }
    
    /* Read index root/allocation */
    uint8_t *buf = xmalloc(4096);  // Index buffer
    ssize_t r = ntfs_attr_pread(idx_attr, 0, 4096, buf);
    if (r <= 0) {
        free(buf);
        return -1;
    }
    
    index_root_t *root = (index_root_t*)buf;
    uint32_t block_size = le32_to_cpu(root->index_block_size);
    /* INDEX_ROOT header (16 bytes) is followed by an INDEX_HEADER
     * whose entries_offset is relative to the start of that header. */
    if (r < 32) { free(buf); return -1; }
    uint32_t entries_offset = le32_to_cpu(*(uint32_t*)(buf + 16));
    uint8_t *entries_ptr = buf + 16 + entries_offset;
    uint8_t *end = buf + r;
    
    /* Verify entries are sorted (collation rule) */
    uint32_t collation = le32_to_cpu(root->collation_rule);
    index_entry_t *prev = NULL;
    
    while (entries_ptr < end) {
        index_entry_t *entry = (index_entry_t*)entries_ptr;
        uint16_t entry_len = le16_to_cpu(entry->length);
        uint16_t flags = le16_to_cpu(entry->flags);
        
        if (entry_len < sizeof(index_entry_t) || entries_ptr + entry_len > end) {
            linchkdsk_warning(ctx, "  Index entry length invalid");
            break;
        }
        
        if (flags & 0x2) {  // INDEX_ENTRY_END - last (dummy) entry
            /* An END entry may also carry a sub-node pointer (NODE bit):
             * that is how a non-resident index is rooted. */
            if ((flags & 0x1) && ctx->verbose)
                linchkdsk_info(ctx, "    Sub-node at VCN %lu",
                               le64_to_cpu(entry->mft_reference));
            if (flags & 0x1)
                index_recurse_allocation(ctx, dir_ni,
                                         le64_to_cpu(entry->mft_reference),
                                         ivc, cb, priv, depth + 1, block_size);
            break;
        }
        
        /* Check ordering only for real leaf keys (subnode entries carry
         * only a VCN and have an empty key). */
        if (prev && !ctx->skip_cycles_check &&
            le16_to_cpu(prev->key_length) >= 0x42 &&
            le16_to_cpu(entry->key_length) >= 0x42) {
            if (!index_compare_entries(prev, entry, collation)) {
                linchkdsk_warning(ctx, "  Index entries out of order (collation rule %u)", collation);
                ivc->corrupted++;
            }
        }
        
        /* Check for sub-node (non-leaf) */
        if (flags & 0x1) {  // INDEX_ENTRY_NODE - has sub-node
            uint64_t sub_vcn = le64_to_cpu(entry->mft_reference);  // Actually VCN in $INDEX_ALLOCATION
            if (ctx->verbose) {
                linchkdsk_info(ctx, "    Sub-node at VCN %lu", sub_vcn);
            }
            /* Recurse into $INDEX_ALLOCATION */
            index_recurse_allocation(ctx, dir_ni, sub_vcn, ivc, cb, priv, depth + 1, block_size);
        }
        
        /* Call callback for leaf entries */
        if (cb && !(flags & 0x1)) {
            int ret = cb(ctx, mft_ref_pack(dir_ni->mft_no, 0), entry, priv);
            if (ret < 0) {
                free(buf);
                return ret;
            }
        }
        
        prev = entry;
        entries_ptr += entry_len;
    }
    
    ivc->verified++;
    free(buf);
    return 0;
}

/* ============================================================
 * Recurse into $INDEX_ALLOCATION for sub-nodes
 * ============================================================ */
int index_recurse_allocation(linchkdsk_ctx_t *ctx, ntfs_inode *dir_ni, uint64_t vcn,
                              struct index_verify_ctx *ivc, index_walk_cb_t cb, void *priv, int depth,
                              uint32_t block_size)
{
    ntfschar namebuf[8];
    ntfs_attr *idx_alloc = ntfs_attr_open(dir_ni, ATTR_INDEX_ALLOCATION,
                                          NTFS_NAME_CONV("$I30", namebuf), 4);
    if (!idx_alloc)
        return -1;
    
    /* Index block size comes from $INDEX_ROOT */
    if (!block_size || block_size > 65536)
        block_size = 4096;
    uint8_t *buf = xmalloc(block_size);
    uint64_t offset = vcn * block_size;
    
    ssize_t r = ntfs_attr_pread(idx_alloc, offset, block_size, buf);
    if (r <= 0) {
        free(buf);
        ntfs_attr_close(idx_alloc);
        return -1;
    }
    
    /* Verify index block header (INDX magic) */
    if (memcmp(buf, "INDX", 4) != 0) {
        linchkdsk_warning(ctx, "  Invalid index block at VCN %lu", vcn);
        ivc->corrupted++;
        free(buf);
        ntfs_attr_close(idx_alloc);
        return -1;
    }
    
    /* INDX header (0x18) followed by INDEX_HEADER whose entries_offset
     * is relative to the start of the INDEX_HEADER. */
    if (r < 0x18 + 16) { free(buf); ntfs_attr_close(idx_alloc); return -1; }
    uint32_t ent_off = le32_to_cpu(*(uint32_t*)(buf + 0x18));
    uint8_t *entries_ptr = buf + 0x18 + ent_off;
    uint8_t *end = buf + r;
    
    while (entries_ptr < end) {
        index_entry_t *entry = (index_entry_t*)entries_ptr;
        uint16_t entry_len = le16_to_cpu(entry->length);
        uint16_t flags = le16_to_cpu(entry->flags);
        
        if (entry_len < sizeof(index_entry_t) || entries_ptr + entry_len > end) break;
        if (flags & 0x2) {  // INDEX_ENTRY_END (may carry a sub-node VCN)
            if (flags & 0x1)
                index_recurse_allocation(ctx, dir_ni,
                                         le64_to_cpu(entry->mft_reference),
                                         ivc, cb, priv, depth + 1, block_size);
            break;
        }

        if (flags & 0x1) {
            uint64_t sub_vcn = le64_to_cpu(entry->mft_reference);
            index_recurse_allocation(ctx, dir_ni, sub_vcn, ivc, cb, priv, depth + 1, block_size);
        } else if (cb) {
            cb(ctx, mft_ref_pack(dir_ni->mft_no, 0), entry, priv);
        }
        
        entries_ptr += entry_len;
    }
    
    ivc->verified++;
    free(buf);
    ntfs_attr_close(idx_alloc);
    return 0;
}

/* ============================================================
 * Compare two index entries per collation rule
 * ============================================================ */
bool index_compare_entries(const index_entry_t *a, const index_entry_t *b, uint32_t collation)
{
    (void)collation;
    /* The $I30 key is a FILE_NAME structure; name length lives at 0x40 and
     * the UTF-16 name starts at 0x42. Compare case-insensitively, matching
     * the COLLATION_FILE_NAME rule (simplified ASCII folding here). */
    const uint8_t *ka = (const uint8_t*)a + sizeof(index_entry_t);
    const uint8_t *kb = (const uint8_t*)b + sizeof(index_entry_t);
    uint8_t len_a = ka[0x40];
    uint8_t len_b = kb[0x40];
    const uint16_t *na = (const uint16_t*)(ka + 0x42);
    const uint16_t *nb = (const uint16_t*)(kb + 0x42);

    uint8_t min_len = len_a < len_b ? len_a : len_b;
    for (uint8_t i = 0; i < min_len; i++) {
        uint16_t ca = le16_to_cpu(na[i]);
        uint16_t cb = le16_to_cpu(nb[i]);
        if (ca >= 'a' && ca <= 'z') ca -= 0x20;
        if (cb >= 'a' && cb <= 'z') cb -= 0x20;
        if (ca != cb) return ca < cb;
    }
    return len_a < len_b;
}

/* Remove one dangling entry using libntfs-3g's index API. */
int index_remove_dangling(linchkdsk_ctx_t *ctx, ntfs_inode *dir_ni,
                          const uint8_t *key, uint32_t key_len)
{
    ntfschar namebuf[8];
    ntfs_index_context *icx = ntfs_index_ctx_get(
        dir_ni, (ntfschar *)NTFS_NAME_CONV("$I30", namebuf), 4);
    if (!icx)
        return -1;

    int rc = -1;
    if (ntfs_index_lookup(key, (int)key_len, icx) == 0) {
        rc = ntfs_index_rm(icx);
        if (rc == 0)
            ntfs_index_entry_mark_dirty(icx);
    }
    ntfs_index_ctx_put(icx);
    return rc;
}

/* ============================================================
 * Rebuild corrupted index (B-tree reconstruction)
 * ============================================================ */
int index_rebuild(linchkdsk_ctx_t *ctx, MFT_REF dir_ref)
{
    if (!chkdsk_can_write(ctx))
        return -1;

    struct mft_verify_ctx *mvc = ctx->mft_ctx;
    uint64_t dir_num = mft_ref_number(dir_ref);
    if (!mvc)
        return -1;

    ntfs_inode *dir_ni = ntfs_inode_open(ctx->vol, dir_num);
    if (!dir_ni)
        return -1;

    /* Re-create a $FILE_NAME link for every child recorded in the MFT whose
     * parent is this directory but which the index no longer references. */
    uint64_t added = 0;
    for (size_t i = 0; i < mvc->size; i++) {
        if (mft_ref_number(mvc->parents[i]) != dir_num)
            continue;
        uint64_t child_num = mft_ref_number(mvc->refs[i]);
        if (child_num == dir_num || child_num < MFT_RECORD_FIRST_USER)
            continue;

        ntfs_inode *ni = ntfs_inode_open(ctx->vol, child_num);
        if (!ni)
            continue;

        ntfs_attr *fn = ntfs_attr_open(ni, ATTR_FILE_NAME, NULL, 0);
        uint8_t val[576];
        ssize_t vlen = fn ? ntfs_attr_pread(fn, 0, sizeof(val), val) : -1;
        if (fn)
            ntfs_attr_close(fn);

        if (vlen >= 0x42) {
            file_name_t *f = (file_name_t *)val;
            uint8_t nlen = f->name_length;
            if (nlen > 0 && 0x42 + nlen * 2 <= (size_t)vlen &&
                mft_ref_number(le64_to_cpu(f->parent_dir)) == dir_num &&
                !refset_contains(ctx, child_num)) {
                if (ntfs_link(ni, dir_ni, f->name, nlen) == 0) {
                    added++;
                    refset_add(ctx, child_num);
                }
            }
        }
        ntfs_inode_close(ni);
    }

    ntfs_inode_close(dir_ni);
    if (added)
        linchkdsk_info(ctx, "  Re-indexed %lu entries in directory %lu",
                       added, dir_num);
    return added ? 0 : -1;
}

/* ============================================================
 * Verify $BITMAP attribute of index allocation
 * ============================================================ */
int index_verify_bitmap(linchkdsk_ctx_t *ctx, ntfs_inode *dir_ni)
{
    ntfschar namebuf[8];
    ntfs_attr *bmp_attr = NULL;
    if (!bmp_attr) return 0;  // No bitmap = no allocation
    
    uint64_t size = bmp_attr->data_size;
    uint8_t *bmp = xmalloc(size);
    ntfs_attr_pread(bmp_attr, 0, size, bmp);
    ntfs_attr_close(bmp_attr);
    
    /* Compare with actual $INDEX_ALLOCATION usage */
    /* TODO: Full verification */
    free(bmp);
    return 0;
}

/* Full rebuild entry point: safe reconciliation (add missing children).
 * Deleting/recreating the B-tree is not enabled: attempts with the low-level
 * libntfs index APIs corrupted the root index on test images. */
int index_rebuild_full(linchkdsk_ctx_t *ctx, MFT_REF dir_ref)
{
    int rc = index_rebuild(ctx, dir_ref);
    if (rc != 0)
        return -1;
    return (index_walk(ctx, dir_ref, NULL, NULL) == 0) ? 0 : -1;
}

int index_walk(linchkdsk_ctx_t *ctx, MFT_REF dir_ref,
               index_walk_cb_t cb, void *priv)
{
    return index_walk_named(ctx, dir_ref, "$I30", cb, priv);
}
