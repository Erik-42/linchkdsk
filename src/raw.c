/*
 * Minimal raw NTFS driver: no libntfs-3g mount required.
 *
 * Reads the boot sector, the $MFT runlist (from MFT record 0) and the
 * $LogFile runlist (from MFT record 2). Enough to inspect and, later,
 * replay a dirty journal that libntfs-3g refuses to mount read-write.
 */

#include "linchkdsk.h"
#include "compat.h"
#include <errno.h>
#include <unistd.h>

static const attr_header_t *find_attr(const uint8_t *rec, uint32_t rec_size,
                                      uint32_t type, const char *stream);
static int append_list_extents(linchkdsk_ctx_t *ctx, const uint8_t *rec,
                               uint32_t rec_size, const char *stream,
                               raw_run_t **runs, size_t *count);

static uint64_t get_le(const uint8_t *p, unsigned n)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static int64_t get_sle(const uint8_t *p, unsigned n)
{
    int64_t v = (int64_t)get_le(p, n);
    unsigned shift = 64 - n * 8;
    if (shift && (p[n - 1] & 0x80))
        v = (int64_t)((uint64_t)v << shift) >> shift;  /* sign extend */
    return v;
}

/* Decompress NTFS mapping pairs into a run array. */
int raw_decompress_runs(const uint8_t *mp, uint32_t mp_len, uint64_t first_vcn,
                        raw_run_t **out, size_t *count)
{
    raw_run_t *runs = NULL;
    size_t n = 0, cap = 0;
    uint64_t vcn = first_vcn;
    int64_t lcn = 0;
    uint32_t i = 0;

    while (i < mp_len) {
        uint8_t hdr = mp[i++];
        if (hdr == 0)
            break;

        unsigned len_bytes = hdr & 0x0f;
        unsigned off_bytes = (hdr >> 4) & 0x0f;
        if (len_bytes == 0 || len_bytes > 8 || off_bytes > 8 ||
            i + len_bytes + off_bytes > mp_len)
            goto fail;

        uint64_t len = get_le(mp + i, len_bytes);
        i += len_bytes;
        int64_t delta = off_bytes ? get_sle(mp + i, off_bytes) : 0;
        i += off_bytes;

        if (len == 0)
            goto fail;

        /* A missing offset field means "no change to the current LCN":
         * that run is sparse/hole, and later runs continue from the same
         * base LCN. */
        bool hole = (off_bytes == 0);
        if (!hole) {
            lcn += delta;
            if (lcn < 0)
                goto fail;
        }

        if (n == cap) {
            cap = cap ? cap * 2 : 8;
            raw_run_t *nr = realloc(runs, cap * sizeof(*runs));
            if (!nr)
                goto fail;
            runs = nr;
        }
        runs[n].vcn = vcn;
        runs[n].lcn = hole ? RAW_LCN_HOLE : (uint64_t)lcn;
        runs[n].len = len;
        n++;
        vcn += len;
    }

    *out = runs;
    *count = n;
    return 0;

fail:
    free(runs);
    *out = NULL;
    *count = 0;
    return -1;
}

/* Map a VCN to an LCN using a run array. */
static int runs_vcn_to_lcn(const raw_run_t *runs, size_t count,
                           uint64_t vcn, uint64_t *lcn)
{
    for (size_t i = 0; i < count; i++) {
        if (vcn >= runs[i].vcn && vcn < runs[i].vcn + runs[i].len) {
            if (runs[i].lcn == RAW_LCN_HOLE)
                return -1;
            *lcn = runs[i].lcn + (vcn - runs[i].vcn);
            return 0;
        }
    }
    return -1;
}

/* Read `len` bytes at a byte offset inside an attribute described by runs. */
static int raw_read_runs(linchkdsk_ctx_t *ctx, const raw_run_t *runs,
                         size_t count, uint64_t offset, void *buf, uint32_t len)
{
    uint8_t *dst = buf;
    uint32_t done = 0;

    while (done < len) {
        uint64_t pos = offset + done;
        uint64_t vcn = pos / ctx->bytes_per_cluster;
        uint32_t in_cluster = (uint32_t)(pos % ctx->bytes_per_cluster);
        uint32_t chunk = ctx->bytes_per_cluster - in_cluster;
        if (chunk > len - done)
            chunk = len - done;

        uint64_t lcn;
        if (runs_vcn_to_lcn(runs, count, vcn, &lcn) != 0) {
            memset(dst + done, 0, chunk);   /* hole */
            done += chunk;
            continue;
        }

        ssize_t r = pread(ctx->device_fd, dst + done, chunk,
                          lcn * ctx->bytes_per_cluster + in_cluster);
        if (r != (ssize_t)chunk)
            return -1;
        done += chunk;
    }
    return 0;
}

/* Write `len` bytes at a byte offset inside an attribute described by runs. */
static int raw_write_runs(linchkdsk_ctx_t *ctx, const raw_run_t *runs,
                          size_t count, uint64_t offset,
                          const void *buf, uint32_t len)
{
    const uint8_t *src = buf;
    uint32_t done = 0;

    while (done < len) {
        uint64_t pos = offset + done;
        uint64_t vcn = pos / ctx->bytes_per_cluster;
        uint32_t in_cluster = (uint32_t)(pos % ctx->bytes_per_cluster);
        uint32_t chunk = ctx->bytes_per_cluster - in_cluster;
        if (chunk > len - done)
            chunk = len - done;

        uint64_t lcn;
        if (runs_vcn_to_lcn(runs, count, vcn, &lcn) != 0)
            return -1;               /* never write into a hole */

        ssize_t r = pwrite(ctx->device_fd, src + done, chunk,
                           lcn * ctx->bytes_per_cluster + in_cluster);
        if (r != (ssize_t)chunk)
            return -1;
        done += chunk;
    }
    return 0;
}

int raw_write_mft_record(linchkdsk_ctx_t *ctx, uint64_t recno, const void *buf)
{
    if (!ctx->mft_runs || !ctx->mft_run_count)
        return -1;
    return raw_write_runs(ctx, ctx->mft_runs, ctx->mft_run_count,
                          recno * ctx->bytes_per_frs, buf, ctx->bytes_per_frs);
}

int raw_write_logfile(linchkdsk_ctx_t *ctx, uint64_t offset,
                      const void *buf, uint32_t len)
{
    if (!ctx->logfile_runs || !ctx->logfile_run_count)
        return -1;
    return raw_write_runs(ctx, ctx->logfile_runs, ctx->logfile_run_count,
                          offset, buf, len);
}

int raw_mft_vcn_to_lcn(linchkdsk_ctx_t *ctx, uint64_t vcn, uint64_t *lcn)
{
    if (!ctx->mft_runs || !ctx->mft_run_count)
        return -1;
    return runs_vcn_to_lcn(ctx->mft_runs, ctx->mft_run_count, vcn, lcn);
}

int raw_read_bitmap(linchkdsk_ctx_t *ctx, uint64_t offset, void *buf, uint32_t len)
{
    if (!ctx->bitmap_runs || !ctx->bitmap_run_count)
        return -1;
    return raw_read_runs(ctx, ctx->bitmap_runs, ctx->bitmap_run_count,
                         offset, buf, len);
}

int raw_write_bitmap(linchkdsk_ctx_t *ctx, uint64_t offset,
                     const void *buf, uint32_t len)
{
    if (!ctx->bitmap_runs || !ctx->bitmap_run_count)
        return -1;
    return raw_write_runs(ctx, ctx->bitmap_runs, ctx->bitmap_run_count,
                          offset, buf, len);
}

void raw_dump_runs(linchkdsk_ctx_t *ctx, const char *name,
                   const raw_run_t *runs, size_t count)
{
    if (!ctx->verbose)
        return;
    linchkdsk_info(ctx, "  raw %s: %zu runs", name, count);
    for (size_t i = 0; i < count && i < 8; i++) {
        if (runs[i].lcn == RAW_LCN_HOLE)
            linchkdsk_info(ctx, "    [%zu] vcn=%lu len=%lu sparse",
                           i, (unsigned long)runs[i].vcn,
                           (unsigned long)runs[i].len);
        else
            linchkdsk_info(ctx, "    [%zu] vcn=%lu lcn=%lu len=%lu",
                           i, (unsigned long)runs[i].vcn,
                           (unsigned long)runs[i].lcn,
                           (unsigned long)runs[i].len);
    }
}

/* Find a non-resident $DATA attribute by stream name (NULL = unnamed). */
static const attr_nonresident_t *find_data_attr_named(const uint8_t *rec,
                                                      uint32_t rec_size,
                                                      const char *stream)
{
    const mft_record_header_t *h = (const mft_record_header_t *)rec;
    uint32_t off = le16_to_cpu(h->first_attr_offset);
    uint8_t slen = stream ? (uint8_t)strlen(stream) : 0;

    while (off + sizeof(attr_header_t) <= rec_size) {
        const attr_header_t *a = (const attr_header_t *)(rec + off);
        uint32_t type = le32_to_cpu(a->type);
        uint32_t len = le32_to_cpu(a->length);

        if (type == 0xffffffff)
            break;
        if (len < sizeof(attr_header_t) || off + len > rec_size)
            break;

        if (type == ATTR_DATA && a->non_resident &&
            a->name_length == slen) {
            bool match = true;
            if (slen) {
                uint16_t noff = le16_to_cpu(a->name_offset);
                if (noff + slen * 2 > len)
                    match = false;
                for (uint8_t i = 0; match && i < slen; i++) {
                    uint16_t c = le16_to_cpu(*(const uint16_t *)
                                             (rec + off + noff + i * 2));
                    if (c != (uint8_t)stream[i])
                        match = false;
                }
            }
            if (match)
                return (const attr_nonresident_t *)a;
        }

        off += len;
    }
    return NULL;
}

static const attr_nonresident_t *find_data_attr(const uint8_t *rec,
                                                uint32_t rec_size)
{
    return find_data_attr_named(rec, rec_size, NULL);
}

/* Load a $DATA runlist from an MFT record into ctx fields. */
static int load_record_runs(linchkdsk_ctx_t *ctx, uint64_t recno,
                            const char *stream, raw_run_t **runs, size_t *count)
{
    uint8_t *rec = xmalloc(ctx->bytes_per_frs);
    if (raw_read_mft_record(ctx, recno, rec) != 0) {
        free(rec);
        return -1;
    }

    const mft_record_header_t *h = (const mft_record_header_t *)rec;
    if (le32_to_cpu(h->magic) != MFT_RECORD_MAGIC) {
        free(rec);
        return -1;
    }

    const attr_nonresident_t *na =
        find_data_attr_named(rec, ctx->bytes_per_frs, stream);
    if (!na) {
        free(rec);
        return -1;
    }

    uint32_t attr_len = le32_to_cpu(na->hdr.length);
    uint16_t mp_off = le16_to_cpu(na->mapping_pairs_offset);
    if (mp_off >= attr_len) {
        free(rec);
        return -1;
    }

    int rc = raw_decompress_runs((const uint8_t *)na + mp_off,
                                 attr_len - mp_off,
                                 le64_to_cpu(na->lowest_vcn),
                                 runs, count);
    free(rec);
    return rc;
}

/* Read MFT record `recno` into buf. */
int raw_read_mft_record(linchkdsk_ctx_t *ctx, uint64_t recno, void *buf)
{
    if (!ctx->mft_runs || !ctx->mft_run_count)
        return -1;
    return raw_read_runs(ctx, ctx->mft_runs, ctx->mft_run_count,
                         recno * ctx->bytes_per_frs, buf, ctx->bytes_per_frs);
}

int raw_read_logfile(linchkdsk_ctx_t *ctx, uint64_t offset, void *buf, uint32_t len)
{
    if (!ctx->logfile_runs || !ctx->logfile_run_count)
        return -1;
    return raw_read_runs(ctx, ctx->logfile_runs, ctx->logfile_run_count,
                         offset, buf, len);
}

/* ============================================================
 * Initialise the raw driver: BPB must already be parsed.
 * ============================================================ */
int raw_init(linchkdsk_ctx_t *ctx)
{
    if (!ctx->bytes_per_cluster || !ctx->bytes_per_frs ||
        !ctx->device_fd)
        return -1;

    /* MFT record 0 is at mft_lcn; read one cluster (records fit) and
     * bootstrap the run list from it. */
    uint32_t boot_len = ctx->bytes_per_cluster;
    if (boot_len < ctx->bytes_per_frs)
        boot_len = ctx->bytes_per_frs;
    uint8_t *boot = xmalloc(boot_len);
    if (pread(ctx->device_fd, boot, boot_len,
              ctx->mft_lcn * ctx->bytes_per_cluster) != (ssize_t)boot_len) {
        free(boot);
        return -1;
    }

    const mft_record_header_t *h = (const mft_record_header_t *)boot;
    if (le32_to_cpu(h->magic) != MFT_RECORD_MAGIC) {
        free(boot);
        return -1;
    }

    /* Extension records / attribute lists are not supported yet: refuse
     * clearly instead of silently using an incomplete $MFT runlist. */
    bool has_attr_list = false;
    {
        uint32_t ao = le16_to_cpu(h->first_attr_offset);
        while (ao + 8 <= boot_len) {
            uint32_t t = le32_to_cpu(*(uint32_t *)(boot + ao));
            uint32_t l = le32_to_cpu(*(uint32_t *)(boot + ao + 4));
            if (t == 0xffffffff || l < 8 || ao + l > boot_len)
                break;
            if (t == ATTR_ATTRIBUTE_LIST) {
                /* Attribute-list bootstrap: decode the base extent first,
                 * install it, then read the extension records it points to. */
                has_attr_list = true;
            }
            ao += l;
        }
    }

    const attr_nonresident_t *na = find_data_attr(boot, boot_len);
    if (!na) {
        free(boot);
        return -1;
    }

    uint32_t attr_len = le32_to_cpu(na->hdr.length);
    uint16_t mp_off = le16_to_cpu(na->mapping_pairs_offset);
    uint64_t data_size = le64_to_cpu(na->data_size);
    if (mp_off >= attr_len ||
        raw_decompress_runs((const uint8_t *)na + mp_off, attr_len - mp_off,
                            le64_to_cpu(na->lowest_vcn),
                            &ctx->mft_runs, &ctx->mft_run_count) != 0) {
        free(boot);
        return -1;
    }
    free(boot);

    ctx->mft_size_clusters = (data_size + ctx->bytes_per_cluster - 1) /
                             ctx->bytes_per_cluster;

    if (has_attr_list) {
        /* Merge the $DATA extents referenced by the $ATTRIBUTE_LIST. */
        uint8_t *rec = xmalloc(ctx->bytes_per_frs);
        if (pread(ctx->device_fd, rec, ctx->bytes_per_frs,
                  ctx->mft_lcn * ctx->bytes_per_cluster) !=
            (ssize_t)ctx->bytes_per_frs) {
            free(rec);
            free(ctx->mft_runs);
            ctx->mft_runs = NULL;
            ctx->mft_run_count = 0;
            return -1;
        }
        if (append_list_extents(ctx, rec, ctx->bytes_per_frs, NULL,
                                &ctx->mft_runs, &ctx->mft_run_count) != 0) {
            free(rec);
            free(ctx->mft_runs);
            ctx->mft_runs = NULL;
            ctx->mft_run_count = 0;
            return -1;
        }
        free(rec);
        ctx->raw_ready = true;   /* allow reading extension records */
    }

    if (load_record_runs(ctx, MFT_RECORD_LOGFILE, NULL,
                         &ctx->logfile_runs, &ctx->logfile_run_count) != 0) {
        linchkdsk_warning(ctx, "raw: cannot load $LogFile runs");
    }
    if (load_record_runs(ctx, MFT_RECORD_BITMAP, NULL,
                         &ctx->bitmap_runs, &ctx->bitmap_run_count) != 0) {
        linchkdsk_warning(ctx, "raw: cannot load $Bitmap runs");
    }
    if (load_record_runs(ctx, MFT_RECORD_BADCLUS, "$Bad",
                         &ctx->badclus_runs, &ctx->badclus_run_count) != 0) {
        /* A volume without bad clusters may lack the stream. */
    }

    if (!ctx->scratch_rec)
        ctx->scratch_rec = xmalloc(ctx->bytes_per_frs);

    ctx->raw_ready = true;
    raw_dump_runs(ctx, "$MFT", ctx->mft_runs, ctx->mft_run_count);
    raw_dump_runs(ctx, "$LogFile", ctx->logfile_runs, ctx->logfile_run_count);
    raw_dump_runs(ctx, "$Bitmap", ctx->bitmap_runs, ctx->bitmap_run_count);
    raw_dump_runs(ctx, "$BadClus:$Bad", ctx->badclus_runs, ctx->badclus_run_count);
    return 0;
}

/* ============================================================
 * Mapping pairs encoder (minimal byte widths).
 * ============================================================ */
static unsigned bytes_for_unsigned(uint64_t v)
{
    unsigned n = 1;
    while (n < 8 && (v >> (n * 8)))
        n++;
    return n;
}

static unsigned bytes_for_signed(int64_t v)
{
    for (unsigned n = 1; n <= 8; n++) {
        int64_t min = -(1LL << (n * 8 - 1));
        int64_t max = (1LL << (n * 8 - 1)) - 1;
        if (v >= min && v <= max)
            return n;
    }
    return 8;
}

int raw_encode_runs(const raw_run_t *runs, size_t count,
                    uint8_t *out, size_t out_cap)
{
    size_t pos = 0;
    int64_t prev_lcn = 0;

    for (size_t i = 0; i < count; i++) {
        uint64_t len = runs[i].len;
        if (len == 0)
            return -1;

        unsigned len_bytes = bytes_for_unsigned(len);
        bool hole = (runs[i].lcn == RAW_LCN_HOLE);
        int64_t delta = 0;
        unsigned off_bytes = 0;

        if (!hole) {
            delta = (int64_t)runs[i].lcn - prev_lcn;
            off_bytes = bytes_for_signed(delta);
            prev_lcn = (int64_t)runs[i].lcn;
        }

        if (len_bytes > 15 || off_bytes > 15)
            return -1;
        if (pos + 1 + len_bytes + off_bytes > out_cap)
            return -1;

        out[pos++] = (uint8_t)((off_bytes << 4) | len_bytes);
        for (unsigned b = 0; b < len_bytes; b++)
            out[pos++] = (uint8_t)(len >> (b * 8));
        for (unsigned b = 0; b < off_bytes; b++)
            out[pos++] = (uint8_t)((uint64_t)delta >> (b * 8));
    }

    if (pos >= out_cap)
        return -1;
    out[pos++] = 0x00;    /* terminator */
    return (int)pos;
}

/* ============================================================
 * Logical (fixup-applied) MFT record read/write.
 * ============================================================ */
static bool mft_apply_usa(uint8_t *rec, uint32_t rec_size, bool write_back,
                          uint32_t secsz)
{
    mft_record_header_t *h = (mft_record_header_t *)rec;
    uint16_t usa_ofs = le16_to_cpu(h->usa_offset);
    uint16_t usa_count = le16_to_cpu(h->usa_count);
    uint16_t new_usn = (uint16_t)(le16_to_cpu(*(uint16_t *)(rec + usa_ofs)) + 1);

    if (usa_count < 2 || secsz < 512 ||
        (uint32_t)(usa_count - 1) * secsz != rec_size ||
        usa_ofs + usa_count * 2 > rec_size)
        return false;

    uint16_t *array = (uint16_t *)(rec + usa_ofs + 2);
    for (uint16_t i = 1; i < usa_count; i++) {
        uint8_t *tail = rec + i * secsz - 2;
        if (write_back) {
            array[i - 1] = *(uint16_t *)tail;
            *(uint16_t *)tail = new_usn;
        } else {
            if (*(uint16_t *)tail != *(uint16_t *)(rec + usa_ofs))
                return false;
            *(uint16_t *)tail = array[i - 1];
        }
    }
    if (write_back)
        *(uint16_t *)(rec + usa_ofs) = new_usn;
    return true;
}

int raw_read_record_logical(linchkdsk_ctx_t *ctx, uint64_t recno, void *buf)
{
    if (raw_read_mft_record(ctx, recno, buf) != 0)
        return -1;
    return mft_apply_usa(buf, ctx->bytes_per_frs, false, ctx->bytes_per_sector) ? 0 : -1;
}

int raw_write_record_logical(linchkdsk_ctx_t *ctx, uint64_t recno, const void *buf)
{
    memcpy(ctx->scratch_rec, buf, ctx->bytes_per_frs);
    if (!mft_apply_usa(ctx->scratch_rec, ctx->bytes_per_frs, true, ctx->bytes_per_sector))
        return -1;
    return raw_write_mft_record(ctx, recno, ctx->scratch_rec);
}

int raw_get_data_runs(linchkdsk_ctx_t *ctx, uint64_t recno,
                      const char *stream, raw_run_t **runs, size_t *count)
{
    uint8_t *rec = xmalloc(ctx->bytes_per_frs);
    if (raw_read_record_logical(ctx, recno, rec) != 0) {
        free(rec);
        return -1;
    }
    const mft_record_header_t *h = (const mft_record_header_t *)rec;
    if (le32_to_cpu(h->magic) != MFT_RECORD_MAGIC) {
        free(rec);
        return -1;
    }
    const attr_nonresident_t *na =
        find_data_attr_named(rec, ctx->bytes_per_frs, stream);
    if (!na) {
        free(rec);
        return -1;
    }
    uint32_t attr_len = le32_to_cpu(na->hdr.length);
    uint16_t mp_off = le16_to_cpu(na->mapping_pairs_offset);
    int rc = -1;
    if (mp_off < attr_len)
        rc = raw_decompress_runs((const uint8_t *)na + mp_off,
                                 attr_len - mp_off,
                                 le64_to_cpu(na->lowest_vcn), runs, count);
    if (rc == 0)
        rc = append_list_extents(ctx, rec, ctx->bytes_per_frs, stream,
                                 runs, count);
    free(rec);
    return rc;
}

int raw_set_data_runs(linchkdsk_ctx_t *ctx, uint64_t recno,
                      const char *stream, const raw_run_t *runs, size_t count,
                      bool update_allocated_size)
{
    if (count == 0)
        return -1;

    uint8_t *rec = xmalloc(ctx->bytes_per_frs);
    if (raw_read_record_logical(ctx, recno, rec) != 0) {
        free(rec);
        return -1;
    }
    mft_record_header_t *h = (mft_record_header_t *)rec;
    if (le32_to_cpu(h->magic) != MFT_RECORD_MAGIC) {
        free(rec);
        return -1;
    }
    attr_nonresident_t *na = (attr_nonresident_t *)
        find_data_attr_named(rec, ctx->bytes_per_frs, stream);
    if (!na) {
        free(rec);
        return -1;
    }

    if (find_attr(rec, ctx->bytes_per_frs, ATTR_ATTRIBUTE_LIST, NULL)) {
        if (ctx->verbose)
            linchkdsk_warning(ctx, "raw: cannot rewrite runs of an attribute "
                              "with $ATTRIBUTE_LIST");
        free(rec);
        return -1;
    }
    uint32_t attr_len = le32_to_cpu(na->hdr.length);
    uint16_t mp_off = le16_to_cpu(na->mapping_pairs_offset);
    if (mp_off >= attr_len || attr_len > ctx->bytes_per_frs) {
        free(rec);
        return -1;
    }

    uint32_t attr_off = (uint32_t)((uint8_t *)na - rec);
    uint8_t *mp = (uint8_t *)na + mp_off;

    /* The attribute may grow into the record's free space when it is the
     * last attribute (the 0xFFFFFFFF terminator follows it). */
    size_t hard_avail = ctx->bytes_per_frs - attr_off - mp_off;
    if (hard_avail > 4)
        hard_avail -= 4;
    size_t avail = attr_len - mp_off;
    bool last_attr = false;
    if (attr_off + attr_len + 4 <= ctx->bytes_per_frs &&
        *(uint32_t *)(rec + attr_off + attr_len) == 0xFFFFFFFFu)
        last_attr = true;
    if (last_attr && hard_avail > avail)
        avail = hard_avail;

    uint8_t *tmp = xmalloc(avail ? avail : 1);
    int n = avail ? raw_encode_runs(runs, count, tmp, avail) : -1;
    if (n <= 0) {
        free(tmp);
        free(rec);
        return -1;
    }

    size_t need = (size_t)mp_off + (size_t)n;
    size_t new_attr_len = (need + 7) & ~(size_t)7;
    if (new_attr_len > attr_len) {
        if (!last_attr || attr_off + new_attr_len + 4 > ctx->bytes_per_frs) {
            free(tmp);
            free(rec);
            return -1;
        }
        memset(rec + attr_off + attr_len, 0, new_attr_len - attr_len);
        *(uint32_t *)(rec + attr_off + new_attr_len) = 0xFFFFFFFFu;
        na->hdr.length = cpu_to_le32((uint32_t)new_attr_len);
        uint32_t used = le32_to_cpu(h->bytes_in_use);
        uint32_t new_used = (uint32_t)(attr_off + new_attr_len + 4);
        new_used = (new_used + 7) & ~7u;
        if (new_used > used)
            h->bytes_in_use = cpu_to_le32(new_used);
    }
    memcpy(mp, tmp, (size_t)n);
    memset(mp + n, 0, new_attr_len - mp_off - (size_t)n);
    free(tmp);

    na->lowest_vcn = cpu_to_le64(runs[0].vcn);
    na->highest_vcn = cpu_to_le64(runs[count - 1].vcn +
                                  runs[count - 1].len - 1);

    if (update_allocated_size) {
        uint64_t alloc = 0;
        for (size_t i = 0; i < count; i++)
            if (runs[i].lcn != RAW_LCN_HOLE)
                alloc += runs[i].len;
        na->allocated_size = cpu_to_le64(alloc * ctx->bytes_per_cluster);
    }

    int rc = raw_write_record_logical(ctx, recno, rec);
    free(rec);
    return rc;
}

/* Find the user file (unnamed $DATA) whose runlist maps `lcn`.
 * Returns the MFT record number and the VCN of that cluster. */
int raw_find_owner(linchkdsk_ctx_t *ctx, uint64_t lcn,
                   uint64_t *recno, uint64_t *vcn)
{
    if (!ctx->mft_runs || !ctx->mft_run_count)
        return -1;

    uint64_t records = ctx->mft_size_clusters * ctx->bytes_per_cluster /
                       ctx->bytes_per_frs;
    uint8_t *rec = xmalloc(ctx->bytes_per_frs);

    for (uint64_t r = MFT_RECORD_FIRST_USER; r < records; r++) {
        if (raw_read_record_logical(ctx, r, rec) != 0)
            continue;
        const mft_record_header_t *h = (const mft_record_header_t *)rec;
        if (le32_to_cpu(h->magic) != MFT_RECORD_MAGIC)
            continue;

        uint32_t off = le16_to_cpu(h->first_attr_offset);
        while (off + sizeof(attr_header_t) <= ctx->bytes_per_frs) {
            const attr_header_t *a = (const attr_header_t *)(rec + off);
            uint32_t type = le32_to_cpu(a->type);
            uint32_t len = le32_to_cpu(a->length);
            if (type == 0xffffffff || len < sizeof(attr_header_t) ||
                off + len > ctx->bytes_per_frs)
                break;

            if (type == ATTR_DATA && a->non_resident && a->name_length == 0) {
                const attr_nonresident_t *na = (const attr_nonresident_t *)a;
                uint16_t mp_off = le16_to_cpu(na->mapping_pairs_offset);
                if (mp_off < len) {
                    raw_run_t *runs = NULL;
                    size_t n = 0;
                    if (raw_decompress_runs(rec + off + mp_off, len - mp_off,
                                            le64_to_cpu(na->lowest_vcn),
                                            &runs, &n) == 0) {
                        for (size_t i = 0; i < n; i++) {
                            if (runs[i].lcn == RAW_LCN_HOLE)
                                continue;
                            if (lcn >= runs[i].lcn &&
                                lcn < runs[i].lcn + runs[i].len) {
                                *recno = r;
                                *vcn = runs[i].vcn + (lcn - runs[i].lcn);
                                free(runs);
                                free(rec);
                                return 0;
                            }
                        }
                    }
                    free(runs);
                }
            }
            off += len;
        }
    }
    free(rec);
    return -1;
}

/* ============================================================
 * Attribute-list support (extension records)
 * ============================================================ */
static bool attr_name_matches(const uint8_t *rec, const attr_header_t *a,
                              const char *stream)
{
    uint8_t slen = stream ? (uint8_t)strlen(stream) : 0;
    if (a->name_length != slen)
        return false;
    if (!slen)
        return true;
    uint16_t noff = le16_to_cpu(a->name_offset);
    for (uint8_t i = 0; i < slen; i++) {
        uint16_t c = le16_to_cpu(*(const uint16_t *)((const uint8_t *)a +
                                                     noff + i * 2));
        if (c != (uint8_t)stream[i])
            return false;
    }
    return true;
}

/* Find an attribute by type and (optional) name. */
static const attr_header_t *find_attr(const uint8_t *rec, uint32_t rec_size,
                                      uint32_t type, const char *stream)
{
    const mft_record_header_t *h = (const mft_record_header_t *)rec;
    uint32_t off = le16_to_cpu(h->first_attr_offset);
    while (off + sizeof(attr_header_t) <= rec_size) {
        const attr_header_t *a = (const attr_header_t *)(rec + off);
        uint32_t t = le32_to_cpu(a->type);
        uint32_t len = le32_to_cpu(a->length);
        if (t == 0xffffffff || len < sizeof(attr_header_t) ||
            off + len > rec_size)
            break;
        if (t == type && attr_name_matches(rec, a, stream))
            return a;
        off += len;
    }
    return NULL;
}

/* Append the $DATA extents described by an $ATTRIBUTE_LIST. */
static int append_list_extents(linchkdsk_ctx_t *ctx, const uint8_t *rec,
                               uint32_t rec_size, const char *stream,
                               raw_run_t **runs, size_t *count)
{
    const attr_header_t *a = find_attr(rec, rec_size, ATTR_ATTRIBUTE_LIST, NULL);
    if (!a)
        return 0;

    if (!a->non_resident) {
        uint32_t vlen = le32_to_cpu(*(const uint32_t *)
                                    ((const uint8_t *)a + 16));
        uint16_t voff = le16_to_cpu(*(const uint16_t *)
                                    ((const uint8_t *)a + 20));
        const uint8_t *p = (const uint8_t *)a + voff;
        const uint8_t *end = p + vlen;
        uint8_t *ext = xmalloc(ctx->bytes_per_frs);
        int rc = 0;
        while (p + 26 <= end) {
            uint32_t type = le32_to_cpu(*(const uint32_t *)p);
            uint16_t elen = le16_to_cpu(*(const uint16_t *)(p + 4));
            uint8_t nl = p[6];
            uint8_t noff = p[7];
            uint64_t mref = le64_to_cpu(*(const uint64_t *)(p + 16));
            uint64_t extno = mft_ref_number(mref);

            if (elen < 26 || p + elen > end)
                break;
            bool name_ok = true;
            uint8_t slen = stream ? (uint8_t)strlen(stream) : 0;
            if (type == ATTR_DATA && nl == slen) {
                for (uint8_t i = 0; i < slen; i++) {
                    uint16_t c = le16_to_cpu(*(const uint16_t *)(p + noff + i * 2));
                    if (c != (uint8_t)stream[i]) { name_ok = false; break; }
                }
            } else if (type == ATTR_DATA) {
                name_ok = false;
            }

            if (type == ATTR_DATA && name_ok && extno != 0 &&
                extno != UINT64_MAX) {
                if (raw_read_record_logical(ctx, extno, ext) == 0) {
                    const attr_nonresident_t *na = (const attr_nonresident_t *)
                        find_attr(ext, ctx->bytes_per_frs, ATTR_DATA, stream);
                    if (na) {
                        uint32_t alen = le32_to_cpu(na->hdr.length);
                        uint16_t mp = le16_to_cpu(na->mapping_pairs_offset);
                        raw_run_t *more = NULL;
                        size_t nmore = 0;
                        if (mp < alen &&
                            raw_decompress_runs((const uint8_t *)na + mp,
                                                alen - mp,
                                                le64_to_cpu(na->lowest_vcn),
                                                &more, &nmore) == 0) {
                            raw_run_t *nr = realloc(*runs,
                                                    (*count + nmore) * sizeof(raw_run_t));
                            if (!nr) { free(more); rc = -1; break; }
                            memcpy(nr + *count, more, nmore * sizeof(raw_run_t));
                            *runs = nr;
                            *count += nmore;
                            free(more);
                        }
                    }
                } else {
                    rc = -1;
                    break;
                }
            }
            p += elen;
        }
        free(ext);
        return rc;
    }
    return -1;   /* non-resident attribute list not supported */
}
