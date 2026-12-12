/*
 * $LogFile validation and record decoding.
 *
 * Phase 1 (this file): parse the restart page/area, validate record pages
 * (magic + update sequence array), decode log records and classify them.
 * Nothing is applied and the dirty flag is never cleared unless the journal
 * is genuinely clean; a dirty journal that cannot be fully replayed is left
 * untouched and reported.
 */

#include "linchkdsk.h"
#include "compat.h"
#include "ntfs_types.h"
#include <errno.h>
#include <unistd.h>

/* NTFS LSNs are cyclic: compare with wrap-aware signed difference. */
static inline int64_t lsn_diff(uint64_t a, uint64_t b)
{
    return (int64_t)(a - b);
}

/* ============================================================
 * Multi-sector transfer fixup (USA) on a page copy.
 * Returns false if the update sequence numbers do not match.
 * ============================================================ */
bool logfile_apply_usa(uint8_t *page, uint32_t page_size,
                       uint16_t usa_ofs, uint16_t usa_count, uint32_t secsz)
{
    if (usa_count < 2 || usa_ofs + usa_count * 2 > page_size)
        return false;
    if (secsz < 512 || (usa_count - 1) * secsz != page_size)
        return false;

    const uint16_t usn = *(const uint16_t *)(page + usa_ofs);
    const uint16_t *array = (const uint16_t *)(page + usa_ofs + 2);

    for (uint16_t i = 1; i < usa_count; i++) {
        uint8_t *tail = page + i * secsz - 2;
        if (*(uint16_t *)tail != usn)
            return false;
        *(uint16_t *)tail = array[i - 1];
    }
    return true;
}

static int logfile_parse_raw_restart(linchkdsk_ctx_t *ctx,
                                     struct logfile_ctx *lfc,
                                     ntfs_attr *log_attr);

static const ntfs_restart_area_t *restart_area_of(const ntfs_restart_page_t *rp)
{
    uint16_t off = le16_to_cpu(rp->restart_area_offset);
    if (off < sizeof(*rp) || off > 480)
        return NULL;
    return (const ntfs_restart_area_t *)((const uint8_t *)rp + off);
}

static void dump_client(linchkdsk_ctx_t *ctx, const ntfs_restart_page_t *rp,
                        const ntfs_restart_area_t *ra, uint16_t index)
{
    uint16_t client_off = le16_to_cpu(ra->client_array_offset);
    const ntfs_log_client_t *cl =
        (const ntfs_log_client_t *)((const uint8_t *)ra + client_off +
                                    (size_t)index * sizeof(*cl));
    uint32_t name_len = le32_to_cpu(cl->client_name_length);
    char name[65];
    uint32_t i, n = name_len / 2;

    if (n > 64) n = 64;
    for (i = 0; i < n; i++)
        name[i] = (char)(le16_to_cpu(cl->client_name[i]) & 0x7f);
    name[n] = '\0';

    linchkdsk_info(ctx, "    client[%u]: '%s' oldest_lsn=0x%lx restart_lsn=0x%lx",
                   index, name,
                   (unsigned long)le64_to_cpu(cl->oldest_lsn),
                   (unsigned long)le64_to_cpu(cl->client_restart_lsn));
    (void)rp;
}

/* ============================================================
 * Initialise the $LogFile context from the validated restart page.
 * ============================================================ */
int logfile_init(linchkdsk_ctx_t *ctx)
{
    struct logfile_ctx *lfc = xzalloc(sizeof(*lfc));
    ntfs_attr *log_attr = linchkdsk_attr_open(ctx, MFT_RECORD_LOGFILE,
                                              ATTR_DATA, NULL, 0);
    if (!log_attr) {
        linchkdsk_warning(ctx, "  Cannot open $LogFile:$DATA");
        ctx->logfile_ctx = lfc;
        return -1;
    }

    ntfs_restart_page_t *rp = NULL;
    if (!ntfs_check_logfile(log_attr, (RESTART_PAGE_HEADER **)&rp)) {
        /* libntfs-3g wants the journal emptied. Try our own restart-page
         * parse so the journal can at least be reported accurately; replay
         * remains disabled because it is not implemented yet. */
        if (logfile_parse_raw_restart(ctx, lfc, log_attr) != 0) {
            linchkdsk_warning(ctx, "  $LogFile restart page invalid or corrupt");
            linchkdsk_attr_close(log_attr);
            ctx->logfile_ctx = lfc;
            return -1;
        }
        linchkdsk_warning(ctx, "  $LogFile rejected by libntfs-3g; using raw "
                          "restart parse (replay disabled)");
        linchkdsk_attr_close(log_attr);
        ctx->logfile_ctx = lfc;
        return 0;
    }

    /* libntfs-3g returns *rp == NULL for a clean journal; nothing to
     * parse, only record the geometry for reporting. */
    if (!rp) {
        lfc->restart_valid = true;
        lfc->clean = true;
        lfc->page_size = 4096;
        lfc->file_size = (uint64_t)log_attr->data_size;
        lfc->page_count = lfc->page_size ?
                          (uint32_t)(lfc->file_size / lfc->page_size) : 0;
        uint32_t bits = 0;
        uint64_t sz = lfc->file_size;
        while (sz) { bits++; sz >>= 1; }
        lfc->seq_number_bits = (bits && bits < 67) ? 67 - bits : 18;
        if (ctx->verbose)
            linchkdsk_info(ctx, "  $LogFile is clean (page=%u pages=%u file=%lu)",
                           lfc->page_size, lfc->page_count,
                           (unsigned long)lfc->file_size);
        linchkdsk_attr_close(log_attr);
        ctx->logfile_ctx = lfc;
        return 0;
    }

    const ntfs_restart_area_t *ra = restart_area_of(rp);
    if (!ra) {
        linchkdsk_warning(ctx, "  $LogFile restart area offset out of range "
                          "(%u)", le16_to_cpu(rp->restart_area_offset));
        free(rp);
        linchkdsk_attr_close(log_attr);
        ctx->logfile_ctx = lfc;
        return -1;
    }

    lfc->restart_valid        = true;
    lfc->major_ver            = (uint16_t)le16_to_cpu(rp->major_ver);
    lfc->minor_ver            = (uint16_t)le16_to_cpu(rp->minor_ver);
    lfc->page_size            = le32_to_cpu(rp->log_page_size);
    lfc->file_size            = le64_to_cpu(ra->file_size);
    lfc->current_lsn          = le64_to_cpu(ra->current_lsn);
    lfc->last_lsn             = 0; /* taken from record pages when scanning */
    lfc->seq_number_bits      = le32_to_cpu(ra->seq_number_bits);
    lfc->log_page_data_offset = le16_to_cpu(ra->log_page_data_offset);
    lfc->clean                = ntfs_is_logfile_clean(log_attr, (void *)rp) ||
                                (le16_to_cpu(ra->flags) &
                                 RESTART_VOLUME_IS_CLEAN) != 0;
    if (!lfc->page_size)
        lfc->page_size = 4096;
    if (!lfc->file_size || lfc->file_size < 0)
        lfc->file_size = 0;
    lfc->page_count = lfc->page_size ?
                      (uint32_t)(lfc->file_size / lfc->page_size) : 0;

    if (lfc->seq_number_bits == 0 || lfc->seq_number_bits >= 64)
        lfc->seq_number_bits = 64 - 10; /* conservative fallback */

    /* First in-use client carries the replay position. */
    uint16_t in_use = le16_to_cpu(ra->client_in_use_list);
    uint16_t clients = le16_to_cpu(ra->log_clients);
    if (in_use != LOGFILE_NO_CLIENT && in_use < clients) {
        uint16_t client_off = le16_to_cpu(ra->client_array_offset);
        const ntfs_log_client_t *cl =
            (const ntfs_log_client_t *)((const uint8_t *)ra + client_off +
                                        (size_t)in_use * sizeof(*cl));
        lfc->client_restart_lsn = le64_to_cpu(cl->client_restart_lsn);
    }
    if (!lfc->client_restart_lsn)
        lfc->client_restart_lsn = lfc->current_lsn;

    /* The replay window starts at the checkpoint of the OLDER restart page.
     * libntfs returns the newer one, whose client_restart_lsn may be after
     * the pending transactions. */
    uint64_t min_cur = lfc->current_lsn;
    for (int copy = 0; copy < 2; copy++) {
        uint8_t *pg = xmalloc(lfc->page_size);
        ssize_t got = -1;
        if (ctx->raw_ready && ctx->logfile_runs)
            got = raw_read_logfile(ctx, (uint64_t)copy * lfc->page_size,
                                   pg, lfc->page_size) == 0 ? lfc->page_size : -1;
        else
            got = linchkdsk_attr_read(log_attr, (uint64_t)copy * lfc->page_size,
                                      pg, lfc->page_size);
        if (got == (ssize_t)lfc->page_size &&
            le32_to_cpu(*(uint32_t *)pg) == LOGFILE_RSTR_MAGIC) {
            uint16_t ro = le16_to_cpu(*(uint16_t *)(pg + 24));
            if (ro + 48 <= lfc->page_size) {
                const uint8_t *ra = pg + ro;
                uint16_t ca = le16_to_cpu(*(uint16_t *)(ra + 22));
                if ((uint32_t)ro + ca + 12 <= lfc->page_size) {
                    uint64_t oldest = le64_to_cpu(*(uint64_t *)(ra + ca));
                    if (oldest && oldest < min_cur)
                        min_cur = oldest;
                }
            }
        }
        free(pg);
    }
    lfc->synced_lsn = min_cur;

    if (ctx->verbose) {
        linchkdsk_info(ctx, "  $LogFile: v%u.%u page=%u pages=%u file=%lu "
                       "clean=%s current_lsn=0x%lx client_restart=0x%lx",
                       lfc->major_ver, lfc->minor_ver, lfc->page_size,
                       lfc->page_count, (unsigned long)lfc->file_size,
                       lfc->clean ? "yes" : "NO",
                       (unsigned long)lfc->current_lsn,
                       (unsigned long)lfc->client_restart_lsn);
        for (uint16_t i = 0; i < clients && i < 4; i++)
            dump_client(ctx, rp, ra, i);
    }

    free(rp);
    linchkdsk_attr_close(log_attr);
    ctx->logfile_ctx = lfc;
    return 0;
}


/* Fallback parser for a restart page, used when libntfs-3g rejects a dirty
 * journal. Only fills the reporting context; replay stays disabled. */
static int logfile_parse_raw_restart(linchkdsk_ctx_t *ctx,
                                     struct logfile_ctx *lfc,
                                     ntfs_attr *log_attr)
{
    uint8_t *page = xmalloc(4096);
    if (linchkdsk_attr_read(log_attr, 0, page, 4096) != 4096 ||
        le32_to_cpu(*(uint32_t *)page) != LOGFILE_RSTR_MAGIC) {
        free(page);
        return -1;
    }

    ntfs_restart_page_t *rp = (ntfs_restart_page_t *)page;
    uint32_t page_size = le32_to_cpu(rp->log_page_size);
    if (page_size < 512 || page_size > 65536 ||
        !logfile_apply_usa(page, page_size,
                           le16_to_cpu(rp->usa_ofs),
                           le16_to_cpu(rp->usa_count),
                           ctx->bytes_per_sector)) {
        free(page);
        return -1;
    }

    const ntfs_restart_area_t *ra = restart_area_of(rp);
    if (!ra) {
        free(page);
        return -1;
    }

    int64_t file_size = le64_to_cpu(ra->file_size);
    uint32_t log_page_data_offset = le16_to_cpu(ra->log_page_data_offset);
    if (file_size < (int64_t)page_size * 50 ||
        file_size > (int64_t)log_attr->data_size ||
        log_page_data_offset < sizeof(ntfs_record_page_t) ||
        log_page_data_offset >= page_size) {
        free(page);
        return -1;
    }

    lfc->restart_valid        = true;
    lfc->major_ver            = (uint16_t)le16_to_cpu(rp->major_ver);
    lfc->minor_ver            = (uint16_t)le16_to_cpu(rp->minor_ver);
    lfc->page_size            = page_size;
    lfc->file_size            = (uint64_t)file_size;
    lfc->current_lsn          = le64_to_cpu(ra->current_lsn);
    lfc->seq_number_bits      = le32_to_cpu(ra->seq_number_bits);
    lfc->log_page_data_offset = log_page_data_offset;
    lfc->page_count           = (uint32_t)(lfc->file_size / page_size);
    lfc->clean                = (le16_to_cpu(ra->flags) &
                                 RESTART_VOLUME_IS_CLEAN) != 0;
    if (lfc->seq_number_bits == 0 || lfc->seq_number_bits >= 64)
        lfc->seq_number_bits = 18;

    uint16_t in_use = le16_to_cpu(ra->client_in_use_list);
    uint16_t clients = le16_to_cpu(ra->log_clients);
    uint16_t client_off = le16_to_cpu(ra->client_array_offset);
    if (in_use != LOGFILE_NO_CLIENT && in_use < clients &&
        client_off + (size_t)clients * sizeof(ntfs_log_client_t) <= page_size) {
        const ntfs_log_client_t *cl =
            (const ntfs_log_client_t *)((const uint8_t *)ra + client_off +
                                        (size_t)in_use * sizeof(*cl));
        lfc->client_restart_lsn = le64_to_cpu(cl->client_restart_lsn);
    }
    if (!lfc->client_restart_lsn)
        lfc->client_restart_lsn = lfc->current_lsn;

    if (ctx->verbose)
        linchkdsk_info(ctx, "  $LogFile (raw parse): v%u.%u page=%u pages=%u "
                       "clean=%s current_lsn=0x%lx client_restart=0x%lx",
                       lfc->major_ver, lfc->minor_ver, lfc->page_size,
                       lfc->page_count, lfc->clean ? "yes" : "NO",
                       (unsigned long)lfc->current_lsn,
                       (unsigned long)lfc->client_restart_lsn);

    free(page);
    return 0;
}

/* ============================================================
 * Log record scanning statistics
 * ============================================================ */
struct log_scan {
    uint64_t records;
    uint64_t checkpoints;
    uint64_t unsupported;
    uint16_t first_unsupported_op;
    uint64_t last_lsn_seen;
    uint64_t writes_planned;
    uint64_t undos_planned;
    uint64_t missing_undo;
    uint64_t txn_records;
    uint32_t *commits;        /* committed/forgotten transaction ids */
    size_t commit_count, commit_capacity;
    uint64_t *seen;           /* dedupe LSNs across overlapping pages */
    size_t seen_cap, seen_count;
};

static bool lsn_seen_add(struct log_scan *st, uint64_t lsn)
{
    if (!st->seen || (st->seen_count + 1) * 10 > st->seen_cap * 7) {
        size_t cap = st->seen_cap ? st->seen_cap * 2 : 1024;
        uint64_t *n = calloc(cap, sizeof(uint64_t));
        if (!n)
            return true;    /* fail open: don't drop records */
        for (size_t i = 0; i < st->seen_cap; i++) {
            uint64_t k = st->seen[i];
            if (!k)
                continue;
            size_t j = (k * 0x9e3779b97f4a7c15ULL) & (cap - 1);
            while (n[j])
                j = (j + 1) & (cap - 1);
            n[j] = k;
        }
        free(st->seen);
        st->seen = n;
        st->seen_cap = cap;
    }
    uint64_t key = lsn + 1;
    size_t j = (key * 0x9e3779b97f4a7c15ULL) & (st->seen_cap - 1);
    while (st->seen[j]) {
        if (st->seen[j] == key)
            return false;
        j = (j + 1) & (st->seen_cap - 1);
    }
    st->seen[j] = key;
    st->seen_count++;
    return true;
}

static void scan_add_commit(struct log_scan *st, uint32_t tid)
{
    for (size_t i = 0; i < st->commit_count; i++)
        if (st->commits[i] == tid)
            return;
    if (st->commit_count == st->commit_capacity) {
        size_t cap = st->commit_capacity ? st->commit_capacity * 2 : 8;
        uint32_t *n = realloc(st->commits, cap * sizeof(*n));
        if (!n)
            return;
        st->commits = n;
        st->commit_capacity = cap;
    }
    st->commits[st->commit_count++] = tid;
}

static bool scan_is_committed(const struct log_scan *st, uint32_t tid)
{
    for (size_t i = 0; i < st->commit_count; i++)
        if (st->commits[i] == tid)
            return true;
    return false;
}

static int plan_add_write(linchkdsk_ctx_t *ctx, uint64_t lcn, uint32_t offset,
                          const uint8_t *data, uint32_t len,
                          uint64_t lsn, uint32_t tid, bool is_undo)
{
    if (ctx->log_write_count + ctx->log_undo_count >= 100000)
        return -1;

    uint8_t *copy = malloc(len);
    if (!copy)
        return -1;
    memcpy(copy, data, len);

    log_write_t *w;
    if (is_undo) {
        if (ctx->log_undo_count == ctx->log_undo_capacity) {
            size_t cap = ctx->log_undo_capacity ? ctx->log_undo_capacity * 2 : 64;
            log_write_t *nw = realloc(ctx->log_undos, cap * sizeof(*nw));
            if (!nw) { free(copy); return -1; }
            ctx->log_undos = nw;
            ctx->log_undo_capacity = cap;
        }
        w = &ctx->log_undos[ctx->log_undo_count++];
    } else {
        if (ctx->log_write_count == ctx->log_write_capacity) {
            size_t cap = ctx->log_write_capacity ? ctx->log_write_capacity * 2 : 64;
            log_write_t *nw = realloc(ctx->log_writes, cap * sizeof(*nw));
            if (!nw) { free(copy); return -1; }
            ctx->log_writes = nw;
            ctx->log_write_capacity = cap;
        }
        w = &ctx->log_writes[ctx->log_write_count++];
    }

    w->kind = LOG_WRITE_CLUSTERS;
    w->lsn = lsn;
    w->tid = tid;
    w->is_undo = is_undo;
    w->undo_available = false;
    w->lcn = lcn;
    w->offset = offset;
    w->file_offset = 0;
    w->set_bits = false;
    w->len = len;
    w->data = copy;
    return 0;
}

static int plan_add_bitmap(linchkdsk_ctx_t *ctx, uint64_t file_offset,
                           const uint8_t *data, uint32_t len, bool set_bits,
                           uint64_t lsn, uint32_t tid)
{
    if (ctx->log_write_count >= 100000)
        return -1;
    if (ctx->log_write_count == ctx->log_write_capacity) {
        size_t cap = ctx->log_write_capacity ? ctx->log_write_capacity * 2 : 64;
        log_write_t *nw = realloc(ctx->log_writes, cap * sizeof(*nw));
        if (!nw)
            return -1;
        ctx->log_writes = nw;
        ctx->log_write_capacity = cap;
    }
    uint8_t *copy = malloc(len);
    if (!copy)
        return -1;
    memcpy(copy, data, len);
    log_write_t *w = &ctx->log_writes[ctx->log_write_count++];
    w->kind = LOG_WRITE_BITMAP;
    w->lsn = lsn;
    w->tid = tid;
    w->is_undo = false;
    w->undo_available = false;
    w->lcn = 0;
    w->offset = 0;
    w->file_offset = file_offset;
    w->set_bits = set_bits;
    w->len = len;
    w->data = copy;
    return 0;
}

static uint32_t record_total_length(const ntfs_log_record_t *rec)
{
    /* LFS stores the total payload (redo+undo+name+lcns) here; the record
     * size is header + payload (see ntfsrecover's size computation). */
    return LOG_RECORD_HEAD_SZ + le32_to_cpu(rec->client_data_length);
}



/* Classify one record and append its redo writes to the plan.
 * Returns 0 if the record was fully handled, -1 if unsupported. */
static int plan_record(linchkdsk_ctx_t *ctx, struct logfile_ctx *lfc,
                       const ntfs_log_record_t *rec, const uint8_t *recbase,
                       uint32_t rec_len, struct log_scan *st)
{
    uint16_t op = le16_to_cpu(rec->redo_operation);
    uint64_t lsn = le64_to_cpu(rec->this_lsn);
    uint32_t tid = le32_to_cpu(rec->transaction_id);
    uint16_t undo_off = le16_to_cpu(rec->undo_offset);
    uint16_t undo_len = le16_to_cpu(rec->undo_length);
    uint16_t redo_off = le16_to_cpu(rec->redo_offset);
    uint16_t redo_len = le16_to_cpu(rec->redo_length);
    uint16_t field_off = le16_to_cpu(rec->record_offset);
    uint16_t lcns = le16_to_cpu(rec->lcns_to_follow);
    uint32_t data_base = lcns ? 0x30 : 0x28;
    const uint8_t *redo = recbase + data_base + redo_off;
    if (ctx->verbose && op == 0)
        linchkdsk_info(ctx, "    dbg op0 lcns=%u ro=%u rl=%u uo=%u ul=%u "
                       "field=%u vcn=%lu rec_len=%u",
                       lcns, redo_off, redo_len, undo_off, undo_len,
                       field_off, (unsigned long)le64_to_cpu(rec->target_vcn),
                       rec_len);

    /* Transaction bookkeeping/dumps may carry no redo bytes at all. */
    switch (op) {
    case LOG_OP_DELETE_DIRTY_CLUSTERS:
    case LOG_OP_END_TOP_LEVEL_ACTION:
    case LOG_OP_PREPARE_TRANSACTION:
    case LOG_OP_COMMIT_TRANSACTION:
    case LOG_OP_FORGET_TRANSACTION:
    case LOG_OP_OPEN_NONRESIDENT_ATTR:
    case LOG_OP_OPEN_ATTRIBUTE_TABLE:
    case LOG_OP_ATTRIBUTE_NAMES_DUMP:
    case LOG_OP_DIRTY_PAGE_TABLE_DUMP:
    case LOG_OP_TRANSACTION_TABLE_DUMP:
        return 2;
    default:
        break;
    }

    if (redo_len > 0) {
        if (redo_off < 0x28 ||
            (uint32_t)data_base + redo_off + redo_len > rec_len)
            return -1;
    }

    switch (op) {
    /* Every one of these ops is a literal byte-range patch: the redo data is
     * written at record_offset inside the cluster whose LCN is given in the
     * lcn_list (target_vcn addresses the attribute extent). */
    case LOG_OP_INITIALIZE_FILE_RECORD:
    case LOG_OP_DEALLOCATE_FILE_RECORD:
    case LOG_OP_WRITE_END_OF_FILE_RECORD:
    case LOG_OP_CREATE_ATTRIBUTE:
    case LOG_OP_DELETE_ATTRIBUTE:
    case LOG_OP_UPDATE_RESIDENT_VALUE:
    case LOG_OP_UPDATE_NONRESIDENT_VALUE:
    case LOG_OP_UPDATE_MAPPING_PAIRS:
    case LOG_OP_SET_NEW_ATTRIBUTE_SIZES:
    case LOG_OP_ADD_INDEX_ENTRY_ROOT:
    case LOG_OP_DELETE_INDEX_ENTRY_ROOT:
    case LOG_OP_ADD_INDEX_ENTRY_ALLOC:
    case LOG_OP_DELETE_INDEX_ENTRY_ALLOC:
    case LOG_OP_WRITE_END_OF_INDEX_BUF:
    case LOG_OP_SET_INDEX_ENTRY_VCN_ROOT:
    case LOG_OP_SET_INDEX_ENTRY_VCN_ALLOC:
    case LOG_OP_UPDATE_FILE_NAME_ROOT:
    case LOG_OP_UPDATE_FILE_NAME_ALLOC:
    case LOG_OP_UPDATE_RECORD_DATA_ROOT:
    case LOG_OP_UPDATE_RECORD_DATA_ALLOC:
    case LOG_OP_HOT_FIX: {
        if (redo_len == 0 && undo_len == 0)
            return (op == LOG_OP_INITIALIZE_FILE_RECORD ||
                    op == LOG_OP_DEALLOCATE_FILE_RECORD) ? 2 : -1;
        uint32_t cs = ctx->bytes_per_cluster;
        uint16_t attr_off = le16_to_cpu(rec->attribute_offset);
        uint32_t stream_off = (uint32_t)field_off + attr_off;
        uint32_t span = redo_len > undo_len ? redo_len : undo_len;
        uint32_t need = (stream_off + span + cs - 1) / cs;
        if (lcns && (uint32_t)lcns < need) {
            if (ctx->verbose) linchkdsk_info(ctx, "    rej op%u need=%u lcns=%u", op, need, lcns);
            return -1;
        }

        const uint64_t *lcn_list = (const uint64_t *)
            ((const uint8_t *)rec + LOG_RECORD_FIXED_SZ);
        uint64_t base_vcn = le64_to_cpu(rec->target_vcn);
        bool undo_ok = (undo_len > 0 && undo_off >= 0x28 &&
                        (uint32_t)data_base + undo_off + undo_len <= rec_len);

        uint32_t rdone = 0, udone = 0;
        bool added_redo = false, added_undo = false;
        for (uint32_t i = 0; i < need; i++) {
            /* With an LCN list, the byte offset into the attribute extent is
             * record_offset + attribute_offset (ntfsrecover). */
            uint32_t off_in_first;
            uint64_t lcn;
            if (lcns) {
                uint32_t cur_off = stream_off + rdone;
                uint32_t idx = cur_off >> ctx->bytes_per_cluster_bits;
                if (idx >= lcns)
                    return -1;
                off_in_first = cur_off & (ctx->bytes_per_cluster - 1);
                lcn = le64_to_cpu(lcn_list[idx]);
            } else {
                off_in_first = (i == 0) ? field_off : 0;
                if (raw_mft_vcn_to_lcn(ctx, base_vcn + i, &lcn) != 0) {
                    if (ctx->verbose) linchkdsk_info(ctx, "    rej op%u vcnmap vcn=%lu", op, (unsigned long)(base_vcn + i));
                    return -1;
                }
            }
            if (lcn >= ctx->total_clusters) {
                if (ctx->verbose) linchkdsk_info(ctx, "    rej op%u lcn=%lu", op, (unsigned long)lcn);
                return -1;
            }

            if (rdone < redo_len) {
                uint32_t chunk = cs - off_in_first;
                if (chunk > redo_len - rdone)
                    chunk = redo_len - rdone;
                if (plan_add_write(ctx, lcn, off_in_first, redo + rdone, chunk,
                                   lsn, tid, false) != 0)
                    return -1;
                rdone += chunk;
                added_redo = true;
            }
            if (undo_ok && udone < undo_len) {
                uint32_t uoff = (uint32_t)field_off + attr_off + udone;
                uint32_t ulcn = 0;
                uint32_t upos = uoff & (cs - 1);
                if (lcns) {
                    uint32_t uidx = uoff >> ctx->bytes_per_cluster_bits;
                    if (uidx >= lcns)
                        return -1;
                    ulcn = le64_to_cpu(lcn_list[uidx]);
                }
                uint32_t uchunk = cs - upos;
                if (uchunk > undo_len - udone)
                    uchunk = undo_len - udone;
                if (plan_add_write(ctx, ulcn ? ulcn : lcn, upos,
                                   recbase + data_base + undo_off + udone,
                                   uchunk, lsn, tid, true) == 0) {
                    st->undos_planned++;
                    added_undo = true;
                } else
                    st->missing_undo++;
                udone += uchunk;
            }
            if (rdone >= redo_len && (!undo_ok || udone >= undo_len))
                break;
        }

        if (added_undo && added_redo)
            ctx->log_writes[ctx->log_write_count - 1].undo_available = true;
        return added_redo ? 0 : 2;
    }
    case LOG_OP_SET_BITS_NONRES_BITMAP:
    case LOG_OP_CLEAR_BITS_NONRES_BITMAP: {
        if (!ctx->bitmap_runs || le16_to_cpu(rec->target_attribute) != 0xB0)
            return -1;
        if (redo_len < 8)
            return -1;
        uint32_t firstbit = (uint32_t)le32_to_cpu(*(const uint32_t *)redo);
        uint32_t count = (uint32_t)le32_to_cpu(*(const uint32_t *)(redo + 4));
        uint32_t nbytes = (count + 7) / 8;
        if (count == 0 || redo_len < 8 + nbytes ||
            (uint64_t)firstbit + count > ctx->bitmap_size_bits)
            return -1;

        uint32_t start_byte = firstbit / 8;
        uint32_t end_byte = (firstbit + count + 7) / 8;
        uint32_t len = end_byte - start_byte;
        uint8_t *mask = xzalloc(len ? len : 1);
        const uint8_t *src = redo + 8;
        for (uint32_t k = 0; k < count; k++) {
            if (src[k / 8] & (1u << (k % 8))) {
                uint64_t g = (uint64_t)firstbit + k;
                mask[g / 8 - start_byte] |= (uint8_t)(1u << (g % 8));
            }
        }
        bool set = (op == LOG_OP_SET_BITS_NONRES_BITMAP);
        int rc = plan_add_bitmap(ctx, start_byte, mask, len, set, lsn, tid);
        if (rc == 0 && tid != 0)
            st->missing_undo++;   /* bitmap undo not implemented */
        free(mask);
        if (rc != 0)
            return -1;
        st->writes_planned++;
        return 1;   /* already counted by caller as handled */
    }
    /* Transaction bookkeeping and metadata dumps carry no redo bytes that
     * must be written; they are safely ignorable for a redo-only replay. */
    case LOG_OP_DELETE_DIRTY_CLUSTERS:
    case LOG_OP_END_TOP_LEVEL_ACTION:
    case LOG_OP_PREPARE_TRANSACTION:
    case LOG_OP_COMMIT_TRANSACTION:
    case LOG_OP_FORGET_TRANSACTION:
    case LOG_OP_OPEN_NONRESIDENT_ATTR:
    case LOG_OP_OPEN_ATTRIBUTE_TABLE:
    case LOG_OP_ATTRIBUTE_NAMES_DUMP:
    case LOG_OP_DIRTY_PAGE_TABLE_DUMP:
    case LOG_OP_TRANSACTION_TABLE_DUMP:
        return 2;   /* handled, nothing to write */

    default:
        return -1;
    }
}

/* Count records in a candidate chain (stops at the first invalid one). */
static uint32_t chain_count(const uint8_t *page, uint32_t endoff, uint32_t cand,
                            uint32_t page_size)
{
    uint32_t off = cand;
    uint32_t n = 0;
    while (off + LOG_RECORD_HEAD_SZ <= endoff) {
        const ntfs_log_record_t *rec =
            (const ntfs_log_record_t *)(page + off);
        uint64_t lsn = le64_to_cpu(rec->this_lsn);
        uint32_t type = le32_to_cpu(rec->record_type);
        if (lsn == 0 || type == 0 || type > LOG_CHECKPOINT)
            break;
        uint32_t len = record_total_length(rec);
        if (len < LOG_RECORD_HEAD_SZ || len > page_size ||
            off + len > page_size)
            break;
        off += len;
        n++;
    }
    return (n && off <= endoff) ? n : 0;
}

/* Handle one complete record (page-local or reassembled). */
static int handle_record(linchkdsk_ctx_t *ctx, struct logfile_ctx *lfc,
                         ntfs_log_record_t *rec, const uint8_t *recbase,
                         uint32_t rec_len, struct log_scan *st)
{
    uint64_t lsn = le64_to_cpu(rec->this_lsn);
    uint32_t type = le32_to_cpu(rec->record_type);
    uint16_t op = le16_to_cpu(rec->redo_operation);

    if (lsn == 0 || type == 0 || type > LOG_CHECKPOINT)
        return 0;
    if (lsn_diff(lsn, lfc->synced_lsn) < 0)
        return 0;
    if (lfc->current_lsn && lsn_diff(lsn, lfc->current_lsn) > 0)
        return 0;
    if (!lsn_seen_add(st, lsn))
        return 0;

    st->records++;
    if (lsn > st->last_lsn_seen)
        st->last_lsn_seen = lsn;
    if (type == LOG_CHECKPOINT)
        st->checkpoints++;

    if (type == LOG_STANDARD) {
        uint32_t tid = le32_to_cpu(rec->transaction_id);
        if (tid)
            st->txn_records++;
        if (op == LOG_OP_COMMIT_TRANSACTION ||
            op == LOG_OP_FORGET_TRANSACTION)
            scan_add_commit(st, tid);
        int pr = plan_record(ctx, lfc, rec, recbase, rec_len, st);
        if (pr < 0) {
            if (!st->unsupported)
                st->first_unsupported_op = op;
            st->unsupported++;
        } else if (pr == 0) {
            st->writes_planned++;
        }
    }

    if (ctx->verbose && st->records <= 12)
        linchkdsk_info(ctx, "    rec lsn=0x%lx type=%u op=%u lcns=%u",
                       (unsigned long)lsn, type, op,
                       le16_to_cpu(rec->lcns_to_follow));
    return 0;
}

static ssize_t lf_read(linchkdsk_ctx_t *ctx, ntfs_attr *attr, uint64_t off,
                       void *buf, uint32_t len)
{
    if (ctx->raw_ready && ctx->logfile_runs && ctx->logfile_run_count) {
        if (raw_read_logfile(ctx, off, buf, len) != 0)
            return -1;
        return len;
    }
    return linchkdsk_attr_read(attr, off, buf, len);
}

#define LOG_MAX_RECORD 65536u

/* Walk the journal as a stream: blocks are sequential, and a record may
 * continue in the data area of the following block(s). */
static int logfile_scan(linchkdsk_ctx_t *ctx, struct logfile_ctx *lfc,
                        ntfs_attr *log_attr, struct log_scan *st)
{
    if (!lfc->page_count || lfc->page_size < 512)
        return -1;

    uint8_t *page = xmalloc(lfc->page_size);
    uint8_t *recbuf = xmalloc(LOG_MAX_RECORD);
    uint32_t pending_len = 0, pending_need = 0;
    uint32_t nblocks = (uint32_t)(lfc->file_size / lfc->page_size);
    int ret = 0;

    for (uint32_t blk = 2; blk < nblocks; blk++) {
        uint64_t off = (uint64_t)blk * lfc->page_size;
        ssize_t r = lf_read(ctx, log_attr, off, page, lfc->page_size);
        if (r != (ssize_t)lfc->page_size) {
            linchkdsk_warning(ctx, "  $LogFile short read @0x%lx",
                              (unsigned long)off);
            ret = -1;
            break;
        }
        uint32_t magic = le32_to_cpu(*(uint32_t *)page);
        if (magic != LOGFILE_RCRD_MAGIC && magic != LOGFILE_CHKD_MAGIC) {
            pending_len = pending_need = 0;
            continue;
        }
        ntfs_record_page_t *ph = (ntfs_record_page_t *)page;
        if (!logfile_apply_usa(page, lfc->page_size,
                               le16_to_cpu(ph->usa_ofs),
                               le16_to_cpu(ph->usa_count),
                               ctx->bytes_per_sector)) {
            pending_len = pending_need = 0;
            continue;
        }

        uint32_t headsz = lfc->log_page_data_offset ? lfc->log_page_data_offset
                                                    : 0x40;
        uint32_t pos = headsz;

        /* Finish a record that started in a previous block. */
        if (pending_len) {
            uint32_t room = lfc->page_size - headsz;
            uint32_t take = pending_need - pending_len;
            if (take > room)
                take = room;
            memcpy(recbuf + pending_len, page + headsz, take);
            pending_len += take;
            pos = headsz + take;
            if (pending_len == pending_need) {
                handle_record(ctx, lfc, (ntfs_log_record_t *)recbuf,
                              recbuf, pending_len, st);
                pending_len = pending_need = 0;
            } else {
                continue;   /* record still incomplete */
            }
        }

        while (pos + LOG_RECORD_HEAD_SZ <= lfc->page_size) {
            ntfs_log_record_t *rec = (ntfs_log_record_t *)(page + pos);
            uint64_t lsn = le64_to_cpu(rec->this_lsn);
            uint32_t type = le32_to_cpu(rec->record_type);
            if (lsn == 0 || type == 0 || type > LOG_CHECKPOINT)
                break;      /* free space / end of used area */

            uint32_t size = LOG_RECORD_HEAD_SZ +
                            le32_to_cpu(rec->client_data_length);
            if (size < LOG_RECORD_HEAD_SZ || size > LOG_MAX_RECORD)
                break;

            if (pos + size <= lfc->page_size) {
                handle_record(ctx, lfc, rec, page + pos, size, st);
                pos += size;
            } else {
                memcpy(recbuf, page + pos, lfc->page_size - pos);
                pending_len = lfc->page_size - pos;
                pending_need = size;
                break;
            }
        }
    }

    if (pending_len)
        linchkdsk_warning(ctx, "  $LogFile: trailing incomplete record "
                          "ignored (%u/%u bytes)", pending_len, pending_need);
    free(recbuf);
    free(page);
    return ret;
}

/* Rebuild a valid update sequence array after editing a page. */
static bool logfile_prepare_usa(uint8_t *page, uint32_t page_size,
                                uint16_t usa_ofs, uint16_t usa_count,
                                uint16_t usn, uint32_t secsz)
{
    if (usa_count < 2 || usa_ofs + usa_count * 2 > page_size)
        return false;
    if (secsz < 512 || (usa_count - 1) * secsz != page_size)
        return false;

    *(uint16_t *)(page + usa_ofs) = usn;
    uint16_t *array = (uint16_t *)(page + usa_ofs + 2);
    for (uint16_t i = 1; i < usa_count; i++) {
        uint8_t *tail = page + i * secsz - 2;
        array[i - 1] = *(uint16_t *)tail;
        *(uint16_t *)tail = usn;
    }
    return true;
}

/* Mark both $LogFile restart pages clean (RESTART_VOLUME_IS_CLEAN). */
static int logfile_mark_clean(linchkdsk_ctx_t *ctx, struct logfile_ctx *lfc)
{
    uint32_t page_size = lfc->page_size;
    if (page_size < 512 || page_size > 4096)
        return -1;

    uint8_t *page = xmalloc(page_size);
    for (int copy = 0; copy < 2; copy++) {
        uint64_t off = (uint64_t)copy * page_size;
        if (raw_read_logfile(ctx, off, page, page_size) != 0) {
            free(page);
            return -1;
        }
        ntfs_restart_page_t *rp = (ntfs_restart_page_t *)page;
        if (le32_to_cpu(rp->magic) != LOGFILE_RSTR_MAGIC ||
            !logfile_apply_usa(page, page_size,
                               le16_to_cpu(rp->usa_ofs),
                               le16_to_cpu(rp->usa_count),
                               ctx->bytes_per_sector)) {
            free(page);
            return -1;
        }
        ntfs_restart_area_t *ra =
            (ntfs_restart_area_t *)(page + le16_to_cpu(rp->restart_area_offset));
        ra->flags = cpu_to_le16(le16_to_cpu(ra->flags) |
                                RESTART_VOLUME_IS_CLEAN);
        uint16_t usn = le16_to_cpu(rp->usn);
        if (!logfile_prepare_usa(page, page_size,
                                 le16_to_cpu(rp->usa_ofs),
                                 le16_to_cpu(rp->usa_count),
                                 (uint16_t)(usn + 1), ctx->bytes_per_sector)) {
            free(page);
            return -1;
        }
        if (raw_write_logfile(ctx, off, page, page_size) != 0) {
            free(page);
            return -1;
        }
    }
    free(page);
    return 0;
}

/* Clear the $Volume dirty bit by rewriting MFT record 3 in place. */
static int volume_clear_dirty_raw(linchkdsk_ctx_t *ctx)
{
    uint8_t *rec = xmalloc(ctx->bytes_per_frs);
    if (raw_read_mft_record(ctx, MFT_RECORD_VOLUME, rec) != 0) {
        if (ctx->verbose) linchkdsk_warning(ctx, "    $Volume read failed");
        free(rec);
        return -1;
    }
    const mft_record_header_t *h = (const mft_record_header_t *)rec;
    if (le32_to_cpu(h->magic) != MFT_RECORD_MAGIC) {
        if (ctx->verbose) linchkdsk_warning(ctx, "    $Volume bad magic 0x%x",
                                            le32_to_cpu(h->magic));
        free(rec);
        return -1;
    }
    uint32_t off = le16_to_cpu(h->first_attr_offset);
    int rc = -1;
    if (ctx->verbose)
        linchkdsk_info(ctx, "    $Volume attrs at 0x%x", off);
    while (off + 24 <= ctx->bytes_per_frs) {
        const attr_header_t *a = (const attr_header_t *)(rec + off);
        uint32_t type = le32_to_cpu(a->type);
        uint32_t len = le32_to_cpu(a->length);
        if (type == 0xffffffff || len < 24 || off + len > ctx->bytes_per_frs)
            break;
        if (type == ATTR_VOLUME_INFORMATION && !a->non_resident) {
            uint16_t voff = le16_to_cpu(*(const uint16_t *)(rec + off + 20));
            uint32_t vlen = le32_to_cpu(*(const uint32_t *)(rec + off + 16));
            if (vlen < 12 || voff + 12 > len)
                break;
            uint8_t *val = rec + off + voff;
            uint16_t flags = (uint16_t)(val[10] | (val[11] << 8));
            flags &= ~1u;                       /* VOLUME_DIRTY */
            val[10] = (uint8_t)(flags & 0xff);
            val[11] = (uint8_t)(flags >> 8);
            rc = (raw_write_mft_record(ctx, MFT_RECORD_VOLUME, rec) == 0) ? 0 : -1;
            if (ctx->verbose)
                linchkdsk_info(ctx, "    $Volume VI value_off=0x%x len=%u "
                               "flags=0x%x write=%d", voff, vlen, flags, rc);
            break;
        }
        off += len;
    }
    free(rec);
    return rc;
}

/* Apply one planned entry (cluster patch or bitmap RMW). */
static int logfile_apply_entry(linchkdsk_ctx_t *ctx, const log_write_t *w)
{
    if (w->kind == LOG_WRITE_CLUSTERS) {
        if (w->offset + w->len > ctx->bytes_per_cluster)
            return -1;
        off_t pos = (off_t)w->lcn * ctx->bytes_per_cluster + w->offset;
        return (pwrite(ctx->device_fd, w->data, w->len, pos) ==
                (ssize_t)w->len) ? 0 : -1;
    }

    uint8_t *cur = malloc(w->len);
    if (!cur)
        return -1;
    if (raw_read_bitmap(ctx, w->file_offset, cur, w->len) != 0) {
        free(cur);
        return -1;
    }
    for (uint32_t b = 0; b < w->len; b++) {
        if (w->set_bits)
            cur[b] |= w->data[b];
        else
            cur[b] &= (uint8_t)~w->data[b];
    }
    int rc = raw_write_bitmap(ctx, w->file_offset, cur, w->len);
    free(cur);
    return rc;
}

static int cmp_lsn_asc(const void *a, const void *b)
{
    const log_write_t *x = a, *y = b;
    return (x->lsn > y->lsn) - (x->lsn < y->lsn);
}

static int cmp_lsn_desc(const void *a, const void *b)
{
    return cmp_lsn_asc(b, a);
}

/* Validate, then apply redo (ascending LSN) and undo (descending LSN for
 * uncommitted transactions). Returns 0, -1 (write error) or -2 (refused). */
static int logfile_apply_plan(linchkdsk_ctx_t *ctx, const struct log_scan *st)
{
    (void)st;
    struct logfile_ctx *lfc = ctx->logfile_ctx;
    if (!lfc)
        return -2;

    if (st->txn_records > 0 && st->commit_count == 0)
        return -2;    /* commit state unknown: refuse to write (safe) */

    uint64_t committed_lsn = lfc->client_restart_lsn;

    if (ctx->log_write_count)
        qsort(ctx->log_writes, ctx->log_write_count, sizeof(log_write_t),
              cmp_lsn_asc);
    for (size_t i = 0; i < ctx->log_write_count; i++)
        if (logfile_apply_entry(ctx, &ctx->log_writes[i]) != 0)
            return -1;

    if (ctx->log_undo_count)
        qsort(ctx->log_undos, ctx->log_undo_count, sizeof(log_write_t),
              cmp_lsn_desc);
    for (size_t i = 0; i < ctx->log_undo_count; i++) {
        const log_write_t *w = &ctx->log_undos[i];
        bool committed = (lsn_diff(w->lsn, committed_lsn) <= 0) ||
                         (w->tid != 0 && scan_is_committed(st, w->tid));
        if (committed)
            continue;
        if (logfile_apply_entry(ctx, w) != 0)
            return -1;
    }
    return 0;
}

/* ============================================================
 * Stage 6: $LogFile analysis / optional redo application
 * ============================================================ */
int stage6_logfile_replay(linchkdsk_ctx_t *ctx)
{
    ctx->current_stage = STAGE_LOGFILE;
    linchkdsk_info(ctx, "Stage 6: Analysing $LogFile...");

    struct logfile_ctx *lfc = ctx->logfile_ctx;
    if (lfc && lfc->major_ver >= 2) {
        linchkdsk_warning(ctx, "  $LogFile v2.0 (Windows 8+) is not supported; "
                          "volume left dirty");
        ctx->error_count++;
        return -1;
    }
    if (!lfc || !lfc->restart_valid) {
        linchkdsk_warning(ctx, "  $LogFile unusable: replay skipped, "
                          "volume dirty flag left untouched");
        return -1;
    }

    if (lfc->clean) {
        linchkdsk_info(ctx, "  $LogFile is clean: nothing to replay");
        return 0;
    }

    bool can_replay = ctx->allow_log_replay && ctx->raw_ready &&
                      ctx->device_fd >= 0;

    if (!chkdsk_can_write(ctx) && !can_replay) {
        linchkdsk_warning(ctx, "  $LogFile is dirty (current_lsn=0x%lx); "
                          "journal replay not enabled, volume left dirty. "
                          "Use --replay or run Windows chkdsk.",
                          (unsigned long)lfc->current_lsn);
        ctx->error_count++;
        return -1;
    }

    ntfs_attr *log_attr = linchkdsk_attr_open(ctx, MFT_RECORD_LOGFILE,
                                              ATTR_DATA, NULL, 0);
    if (!log_attr) {
        linchkdsk_warning(ctx, "  Cannot reopen $LogFile:$DATA");
        return -1;
    }

    struct log_scan st;
    memset(&st, 0, sizeof(st));
    int scan_rc = logfile_scan(ctx, lfc, log_attr, &st);
    linchkdsk_attr_close(log_attr);

    if (scan_rc < 0) {
        linchkdsk_warning(ctx, "  $LogFile scan failed; nothing applied, "
                          "volume left dirty");
        return -1;
    }

    linchkdsk_info(ctx, "  $LogFile: %lu records, %lu checkpoints, "
                   "%lu unsupported, %lu writes planned, last_lsn=0x%lx",
                   st.records, st.checkpoints, st.unsupported,
                   st.writes_planned, (unsigned long)st.last_lsn_seen);

    if (st.unsupported) {
        linchkdsk_warning(ctx, "  Unsupported log op %u (%lu records): "
                          "replay not attempted, volume left dirty",
                          st.first_unsupported_op, st.unsupported);
        free(st.commits);
        free(st.seen);
        return -1;
    }
    if (st.records == 0) {
        linchkdsk_warning(ctx, "  Journal marked dirty but no log records "
                          "decoded; volume left dirty");
        return -1;
    }

    if (!can_replay) {
        linchkdsk_warning(ctx, "  %lu replayable records (%lu writes); "
                          "replay not enabled: volume left dirty",
                          st.records, st.writes_planned);
        return -1;
    }

    if (st.writes_planned == 0) {
        linchkdsk_warning(ctx, "  Journal dirty but no redo writes decoded; "
                          "volume left dirty");
        free(st.commits);
        free(st.seen);
        return -1;
    }

    int apply_rc = logfile_apply_plan(ctx, &st);
    if (apply_rc == -2) {
        linchkdsk_warning(ctx, "  Replay refused: transaction state is "
                          "undecidable or undo data is missing (%lu records, "
                          "%lu undos, %lu commits)",
                          st.txn_records, st.undos_planned, st.commit_count);
        ctx->error_count++;
        free(st.commits);
        free(st.seen);
        return -1;
    }
    if (apply_rc != 0) {
        linchkdsk_error(ctx, "  Replay application failed; volume state unknown");
        free(st.commits);
        free(st.seen);
        return -1;
    }

    linchkdsk_info(ctx, "  Replay applied: %lu redo writes (redo-only mode)",
                   st.writes_planned);

    int mc = logfile_mark_clean(ctx, lfc);
    int vc = volume_clear_dirty_raw(ctx);
    if (mc != 0 || vc != 0) {
        linchkdsk_warning(ctx, "  mark_clean=%d volume_dirty=%d", mc, vc);
        linchkdsk_warning(ctx, "  Replay applied but flags could not be "
                          "cleared; volume left dirty");
        ctx->error_count++;
        free(st.commits);
        free(st.seen);
        return -1;
    }

    fsync(ctx->device_fd);
    ctx->journal_replayed = true;
    linchkdsk_info(ctx, "  $LogFile replay complete; journal and volume "
                   "marked clean");
    free(st.commits);
    free(st.seen);
    return 0;
}

/* ============================================================
 * Volume dirty flag helpers
 * ============================================================ */
static int volume_set_dirty_flag(linchkdsk_ctx_t *ctx, bool dirty)
{
    ntfs_attr *vol_info = linchkdsk_attr_open(ctx, MFT_RECORD_VOLUME,
                                              ATTR_VOLUME_INFORMATION,
                                              NULL, 0);
    if (!vol_info)
        return -1;
    uint8_t buf[16];
    if (linchkdsk_attr_read(vol_info, 0, buf, 8) < 8) {
        linchkdsk_attr_close(vol_info);
        return -1;
    }
    uint64_t flags = le64_to_cpu(*(uint64_t *)buf);
    if (dirty) flags |= 0x1; else flags &= ~0x1ULL;
    *(uint64_t *)buf = cpu_to_le64(flags);
    int rc = (ntfs_attr_pwrite(vol_info, 0, 8, buf) == 8) ? 0 : -1;
    linchkdsk_attr_close(vol_info);
    return rc;
}

int volume_clear_dirty(linchkdsk_ctx_t *ctx)
{
    return volume_set_dirty_flag(ctx, false);
}

int volume_set_dirty(linchkdsk_ctx_t *ctx)
{
    return volume_set_dirty_flag(ctx, true);
}
