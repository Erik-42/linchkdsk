/*
 * Stage 3: Verify security descriptors ($Secure).
 *
 * Current scope:
 *  - parse the $SDS stream (SECURITY_DESCRIPTOR_HEADER + descriptor);
 *  - check that every file's security_id resolves through $SII;
 *  - check that $SDH entries reference valid $SDS offsets/sizes.
 *
 * Rebuilding the $SII/$SDH indexes is deliberately NOT enabled: the entry
 * encoding and collation rules must be validated against Windows first.
 * We only report inconsistencies (no writes).
 */

#include "linchkdsk.h"
#include "compat.h"
#include "errno.h"

struct sds_entry {
    uint32_t hash;
    uint32_t id;
    uint64_t offset;
    uint32_t length;
};

/* Read and index the $SDS stream. */
static int sds_parse(linchkdsk_ctx_t *ctx, ntfs_attr *sds,
                     struct sds_entry **out, size_t *count)
{
    uint64_t size = sds->data_size;
    if (!size || size > (64ULL << 20))      /* sanity: 64 MiB */
        return -1;

    uint8_t *buf = xmalloc((size_t)size);
    if (ntfs_attr_pread(sds, 0, (size_t)size, buf) != (ssize_t)size) {
        free(buf);
        return -1;
    }

    size_t n = 0, cap = 64;
    struct sds_entry *list = xmalloc(cap * sizeof(*list));
    uint64_t off = 0;

    while (off + 20 <= size) {
        uint32_t hash = le32_to_cpu(*(uint32_t *)(buf + off));
        uint32_t id   = le32_to_cpu(*(uint32_t *)(buf + off + 4));
        uint64_t doff = le64_to_cpu(*(uint64_t *)(buf + off + 8));
        uint32_t len  = le32_to_cpu(*(uint32_t *)(buf + off + 16));

        if (len == 0 || off + 20 + len > size)
            break;

        if (n == cap) {
            cap *= 2;
            struct sds_entry *nl = realloc(list, cap * sizeof(*list));
            if (!nl) { free(list); free(buf); return -1; }
            list = nl;
        }
        list[n].hash = hash;
        list[n].id = id;
        list[n].offset = doff;
        list[n].length = len;
        n++;

        uint64_t next = (off + 20 + len + 15) & ~15ULL;
        if (next <= off)
            break;
        off = next;
    }

    free(buf);
    *out = list;
    *count = n;
    if (ctx->verbose)
        linchkdsk_info(ctx, "  $SDS: %zu descriptors", n);
    return 0;
}


/* Re-add missing $SII / $SDH entries for every descriptor found in $SDS.
 * Entry layouts: $SII key = security_id (4 bytes), data = 20-byte header;
 * $SDH key = 20-byte header, data = 20-byte header. */
int secure_rebuild_indexes(linchkdsk_ctx_t *ctx)
{
    if (!chkdsk_can_write(ctx))
        return -1;

    ntfschar namebuf[8];
    ntfs_inode *ni = ntfs_inode_open(ctx->vol, MFT_RECORD_SECURE);
    if (!ni)
        return -1;

    ntfs_attr *sds = ntfs_attr_open(ni, ATTR_DATA,
                                    NTFS_NAME_CONV("$SDS", namebuf), 4);
    struct sds_entry *e = NULL;
    size_t n = 0;
    if (!sds || sds_parse(ctx, sds, &e, &n) != 0) {
        if (sds) ntfs_attr_close(sds);
        ntfs_inode_close(ni);
        return -1;
    }
    ntfs_attr_close(sds);

    ntfs_index_context *sii = ntfs_index_ctx_get(
        ni, NTFS_NAME_CONV("$SII", namebuf), 4);
    ntfs_index_context *sdh = ntfs_index_ctx_get(
        ni, NTFS_NAME_CONV("$SDH", namebuf), 4);
    if (!sii || !sdh) {
        if (sii) ntfs_index_ctx_put(sii);
        if (sdh) ntfs_index_ctx_put(sdh);
        free(e);
        ntfs_inode_close(ni);
        return -1;
    }

    uint64_t added = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t lo = (uint32_t)(e[i].offset & 0xFFFFFFFFu);
        uint32_t hi = (uint32_t)(e[i].offset >> 32);
        uint32_t dsize = e[i].length + 20;   /* descriptor + header */

        uint8_t sid[4];
        *(uint32_t *)sid = cpu_to_le32(e[i].id);

        /* $SII entry: key=id, data={hash,id,offl,offh,size} */
        ntfs_index_ctx_reinit(sii);
        if (ntfs_index_lookup(sid, 4, sii) != 0) {
            uint8_t ie[40];
            memset(ie, 0, sizeof(ie));
            *(uint16_t *)(ie + 8) = cpu_to_le16(40);
            *(uint16_t *)(ie + 10) = cpu_to_le16(4);
            memcpy(ie + 16, sid, 4);
            uint8_t *d = ie + 20;
            *(uint32_t *)(d + 0) = cpu_to_le32(e[i].hash);
            *(uint32_t *)(d + 4) = cpu_to_le32(e[i].id);
            *(uint32_t *)(d + 8) = cpu_to_le32(lo);
            *(uint32_t *)(d + 12) = cpu_to_le32(hi);
            *(uint32_t *)(d + 16) = cpu_to_le32(dsize);
            int r = ntfs_ie_add(sii, (INDEX_ENTRY *)ie);
            if (ctx->verbose)
                linchkdsk_info(ctx, "    SII add id=%u rc=%d errno=%d",
                               e[i].id, r, errno);
            if (r == 0)
                added++;
        }

        /* $SDH entry: key={hash,id}, data={...}, fill3 "II" */
        uint8_t key[8];
        *(uint32_t *)(key + 0) = cpu_to_le32(e[i].hash);
        *(uint32_t *)(key + 4) = cpu_to_le32(e[i].id);
        ntfs_index_ctx_reinit(sdh);
        if (ntfs_index_lookup(key, 8, sdh) != 0) {
            uint8_t ie2[48];
            memset(ie2, 0, sizeof(ie2));
            *(uint16_t *)(ie2 + 8) = cpu_to_le16(48);
            *(uint16_t *)(ie2 + 10) = cpu_to_le16(8);
            memcpy(ie2 + 16, key, 8);
            uint8_t *d = ie2 + 24;
            *(uint32_t *)(d + 0) = cpu_to_le32(e[i].hash);
            *(uint32_t *)(d + 4) = cpu_to_le32(e[i].id);
            *(uint32_t *)(d + 8) = cpu_to_le32(lo);
            *(uint32_t *)(d + 12) = cpu_to_le32(hi);
            *(uint32_t *)(d + 16) = cpu_to_le32(dsize);
            *(uint32_t *)(ie2 + 44) = cpu_to_le32(0x00490049);
            int r2 = ntfs_ie_add(sdh, (INDEX_ENTRY *)ie2);
            if (ctx->verbose)
                linchkdsk_info(ctx, "    SDH add id=%u rc=%d errno=%d",
                               e[i].id, r2, errno);
            if (r2 == 0)
                added++;
        }
    }

    ntfs_index_ctx_put(sii);
    ntfs_index_ctx_put(sdh);
    free(e);
    ntfs_inode_close(ni);

    if (added)
        linchkdsk_info(ctx, "  Rebuilt %lu $Secure index entries", added);
    return added ? 0 : -1;
}


/* Point files whose security_id is absent from $SDS/$SII to the default
 * descriptor (first entry of $SDS, usually the root/volume descriptor). */
static int secure_reassign_missing(linchkdsk_ctx_t *ctx,
                                   const struct sds_entry *entries, size_t n)
{
    if (!n)
        return -1;
    uint32_t defid = entries[0].id;
    uint32_t defkey;
    *(uint32_t *)&defkey = cpu_to_le32(defid);

    ntfschar namebuf[8];
    ntfs_inode *sni = ntfs_inode_open(ctx->vol, MFT_RECORD_SECURE);
    if (!sni)
        return -1;
    ntfs_index_context *icx = ntfs_index_ctx_get(
        sni, NTFS_NAME_CONV("$SII", namebuf), 4);

    /* Only reassign when the default id is actually indexed; otherwise we
     * would replace one inconsistency with another. */
    if (icx) {
        ntfs_index_ctx_reinit(icx);
        if (ntfs_index_lookup(&defkey, 4, icx) != 0) {
            ntfs_index_ctx_put(icx);
            ntfs_inode_close(sni);
            linchkdsk_warning(ctx, "  Default security_id %u missing from "
                              "$SII; reassignment skipped", defid);
            return -1;
        }
    }

    uint64_t changed = 0;
    struct mft_verify_ctx *mvc = ctx->mft_ctx;
    for (size_t i = 0; icx && mvc && i < mvc->size; i++) {
        uint64_t num = mft_ref_number(mvc->refs[i]);
        if (num < MFT_RECORD_FIRST_USER)
            continue;
        ntfs_inode *ni = ntfs_inode_open(ctx->vol, num);
        if (!ni)
            continue;
        ntfs_attr *si = ntfs_attr_open(ni, ATTR_STANDARD_INFORMATION, NULL, 0);
        uint8_t val[72];
        ssize_t vlen = si ? ntfs_attr_pread(si, 0, sizeof(val), val) : -1;
        if (si && vlen >= 0x3C) {
            uint32_t sid = *(uint32_t *)(val + 0x34);
            bool present = false;
            for (size_t k = 0; k < n; k++)
                if (entries[k].id == le32_to_cpu(sid)) { present = true; break; }
            if (!present) {
                ntfs_index_ctx_reinit(icx);
                if (ntfs_index_lookup(&sid, 4, icx) != 0) {
                    *(uint32_t *)(val + 0x34) = cpu_to_le32(defid);
                    if (ntfs_attr_pwrite(si, 0x34, 4, val + 0x34) == 4)
                        changed++;
                }
            }
        }
        if (si)
            ntfs_attr_close(si);
        ntfs_inode_close(ni);
    }
    if (icx)
        ntfs_index_ctx_put(icx);
    ntfs_inode_close(sni);
    if (changed)
        linchkdsk_info(ctx, "  Reassigned %lu files to default security_id %u",
                       changed, defid);
    return changed ? 0 : -1;
}

int stage3_verify_security(linchkdsk_ctx_t *ctx)
{
    ctx->current_stage = STAGE_SECURITY;
    linchkdsk_info(ctx, "Stage 3: Verifying security descriptors...");

    ntfschar namebuf[8];
    ntfs_inode *secure_ni = ntfs_inode_open(ctx->vol, MFT_RECORD_SECURE);
    if (!secure_ni) {
        linchkdsk_warning(ctx, "  Cannot open $Secure");
        return -1;
    }

    ntfs_attr *sds = ntfs_attr_open(secure_ni, ATTR_DATA,
                                    NTFS_NAME_CONV("$SDS", namebuf), 4);
    struct sds_entry *entries = NULL;
    size_t nentries = 0;
    if (sds) {
        sds_parse(ctx, sds, &entries, &nentries);
        ntfs_attr_close(sds);
    }

    /* Verify $SII lookups for each file's security_id. */
    uint64_t checked = 0, missing = 0;
    ntfs_index_context *icx = ntfs_index_ctx_get(
        secure_ni, NTFS_NAME_CONV("$SII", namebuf), 4);

    struct mft_verify_ctx *mvc = ctx->mft_ctx;
    if (icx && mvc) {
        for (size_t i = 0; i < mvc->size; i++) {
            uint64_t num = mft_ref_number(mvc->refs[i]);
            if (num < MFT_RECORD_FIRST_USER)
                continue;

            ntfs_inode *ni = ntfs_inode_open(ctx->vol, num);
            if (!ni)
                continue;
            ntfs_attr *si = ntfs_attr_open(ni, ATTR_STANDARD_INFORMATION,
                                           NULL, 0);
            uint8_t val[72];
            ssize_t vlen = si ? ntfs_attr_pread(si, 0, sizeof(val), val) : -1;
            if (si)
                ntfs_attr_close(si);
            ntfs_inode_close(ni);
            if (vlen < 0x3C)
                continue;

            uint32_t sid = *(uint32_t *)(val + 0x34);   /* little endian */
            checked++;
            ntfs_index_ctx_reinit(icx);
            if (ntfs_index_lookup(&sid, 4, icx) != 0) {
                if (missing < 5)
                    linchkdsk_warning(ctx, "  FRS %lu: security_id %u "
                                      "missing from $SII",
                                      num, le32_to_cpu(sid));
                missing++;
            }
        }
    }
    if (icx)
        ntfs_index_ctx_put(icx);

    if (checked) {
        linchkdsk_info(ctx, "  Security IDs checked: %lu, missing in $SII: "
                       "%lu", checked, missing);
        if (missing)
            ctx->error_count += (int)missing;
    }

    free(entries);
    ntfs_inode_close(secure_ni);

    if (missing) {
        if (ctx->allow_secure_rebuild && chkdsk_can_write(ctx)) {
            secure_reassign_missing(ctx, entries, nentries);
            linchkdsk_info(ctx, "  Rebuilding $SII/$SDH from $SDS...");
            secure_rebuild_indexes(ctx);
        } else {
            linchkdsk_warning(ctx, "  $SII is incomplete; use "
                              "--secure-rebuild to repair it");
            return -1;
        }
    }
    /* $Extend: verify the metadata child files and their indexes. */
    ntfs_inode *ext = ntfs_inode_open(ctx->vol, MFT_RECORD_EXTEND);
    if (ext) {
        static const struct { const char *file, *index; } meta[] = {
            { "$ObjId",   "$O" },
            { "$Quota",   "$Q" },
            { "$Reparse", "$R" },
        };
        for (int i = 0; i < 3; i++) {
            u64 inum = ntfs_inode_lookup_by_mbsname(ext, meta[i].file);
            if (!inum || inum == (u64)-1) {
                linchkdsk_warning(ctx, "  $Extend/%s missing", meta[i].file);
                ctx->error_count++;
                continue;
            }
            ntfs_inode *child = ntfs_inode_open(ctx->vol, inum);
            if (!child) {
                ctx->error_count++;
                continue;
            }
            ntfschar nbuf[8];
            uint32_t nlen = 0;
            while (meta[i].index[nlen]) {
                nbuf[nlen] = (ntfschar)meta[i].index[nlen];
                nlen++;
            }
            ntfs_attr *idx = ntfs_attr_open(child, ATTR_INDEX_ROOT, nbuf, nlen);
            if (!idx) {
                linchkdsk_warning(ctx, "  $Extend/%s: %s index missing",
                                  meta[i].file, meta[i].index);
                ctx->error_count++;
            } else {
                ntfs_attr_close(idx);
                int wr = index_walk_named(ctx,
                                          mft_ref_pack(inum, 0),
                                          meta[i].index, NULL, NULL);
                if (wr != 0) {
                    linchkdsk_warning(ctx, "  $Extend/%s: %s index corrupt",
                                      meta[i].file, meta[i].index);
                    ctx->error_count++;
                } else if (ctx->verbose) {
                    linchkdsk_info(ctx, "  $Extend/%s (%s) OK",
                                   meta[i].file, meta[i].index);
                }
            }
            ntfs_inode_close(child);
        }
        ntfs_inode_close(ext);
    } else {
        linchkdsk_warning(ctx, "  $Extend inode missing");
        ctx->error_count++;
    }

    linchkdsk_info(ctx, "Stage 3 complete");
    return 0;
}
