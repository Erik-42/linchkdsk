#ifndef LINCHKDSK_H
#define LINCHKDSK_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <time.h>
#include "ntfs3g_stub.h"
#include "ntfs_types.h"
#include "compat.h"

/* MFT verification context */
struct mft_verify_ctx {
    uint64_t total_records;
    uint64_t processed;
    uint64_t corrupted;
    uint64_t orphans;
    uint64_t repaired;
    /* FRS -> parent mapping (for orphan detection) */
    uint64_t *refs;
    uint64_t *parents;
    size_t size;
    size_t capacity;
};

/* $LogFile replay context */
struct logfile_ctx {
    uint64_t current_lsn;
    uint64_t last_lsn;
    uint64_t client_restart_lsn;
    uint64_t synced_lsn;          /* older restart area checkpoint */
    uint64_t file_size;
    uint32_t seq_number_bits;
    uint32_t page_size;
    uint32_t page_count;
    uint32_t log_page_data_offset;
    uint16_t major_ver, minor_ver;
    bool clean;
    bool restart_valid;
};

/* ============================================================
 * Compatibilité Windows/Linux types (depuis ulib.dll/untfs.dll)
 * ============================================================ */
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint16_t USHORT;
typedef int16_t SHORT;
typedef uint8_t UCHAR;
typedef int8_t CHAR;
typedef void *PVOID;
#ifdef NTFS3G_STUB
typedef uint64_t LCN;      // Logical Cluster Number
typedef uint64_t VCN;      // Virtual Cluster Number
typedef uint64_t LSN;      // Log Sequence Number
typedef uint64_t MFT_REF;  // MFT File Reference (64-bit: 48-bit number + 16-bit sequence)
#endif

/* ============================================================
 * Constantes NTFS (depuis untfs.dll/ifsutil.dll)
 * ============================================================ */
#define NTFS_SIGNATURE        0x202020205346544eULL  // "NTFS    "
#define MFT_RECORD_MAGIC      0x454c4946             // "FILE"
#define INDEX_ROOT_MAGIC      0x58444e49             // "INDX"
#define LOG_RECORD_MAGIC      0x43524652             // "RCRF" (restart) / "RCRD" (record)

#define ATTR_STANDARD_INFORMATION   0x10
#define ATTR_ATTRIBUTE_LIST         0x20
#define ATTR_FILE_NAME              0x30
#define ATTR_OBJECT_ID              0x40
#define ATTR_SECURITY_DESCRIPTOR    0x50
#define ATTR_VOLUME_NAME            0x60
#define ATTR_VOLUME_INFORMATION     0x70
#define ATTR_DATA                   0x80
#define ATTR_INDEX_ROOT             0x90
#define ATTR_INDEX_ALLOCATION       0xA0
#define ATTR_BITMAP                 0xB0
#define ATTR_REPARSE_POINT          0xC0
#define ATTR_EA_INFORMATION         0xD0
#define ATTR_EA                     0xE0
#define ATTR_LOGGED_UTILITY_STREAM  0x100

/* System file MFT record numbers (depuis CreateElementaryStructures) */
#define MFT_RECORD_MFT          0
#define MFT_RECORD_MFTMIRR      1
#define MFT_RECORD_LOGFILE      2
#define MFT_RECORD_VOLUME       3
#define MFT_RECORD_ATTRDEF      4
#define MFT_RECORD_ROOT         5
#define MFT_RECORD_BITMAP       6
#define MFT_RECORD_BOOT         7
#define MFT_RECORD_BADCLUS      8
#define MFT_RECORD_SECURE       9
#define MFT_RECORD_UPCASE       10
#define MFT_RECORD_EXTEND       11
#define MFT_RECORD_FIRST_USER   12

/* CHKDSK Fix Levels (depuis VOL_LIODPDRV::ChkDsk) */
typedef enum {
    CHKDSK_LEVEL_READONLY   = 0,  // Check only
    CHKDSK_LEVEL_FIX        = 1,  // /f - fix errors
    CHKDSK_LEVEL_VERIFY     = 2,  // Verify only
    CHKDSK_LEVEL_SCAN       = 3,  // Online scan
    CHKDSK_LEVEL_R_FIX      = 4,  // /r - fix + bad sectors
    CHKDSK_LEVEL_R_VERIFY   = 5   // /r verify
} chkdsk_level_t;

/* Raw allocation runs (mapping pairs decompressed) */
typedef struct {
    uint64_t vcn;
    uint64_t lcn;   /* UINT64_MAX = hole */
    uint64_t len;
} raw_run_t;

#define RAW_LCN_HOLE UINT64_MAX

/* Planned write produced by log replay analysis */
typedef enum {
    LOG_WRITE_CLUSTERS = 0,   /* write data at lcn + offset            */
    LOG_WRITE_BITMAP   = 1,   /* OR (set) or AND-NOT (clear) $Bitmap   */
} log_write_kind_t;

typedef struct {
    log_write_kind_t kind;
    uint64_t lsn;         /* ordering key                              */
    uint32_t tid;         /* transaction id (0 = system)               */
    bool is_undo;         /* entry comes from undo data                */
    bool undo_available;  /* redo entry: undo data was also queued     */
    uint64_t lcn;         /* CLUSTERS: target cluster                  */
    uint32_t offset;      /* CLUSTERS: byte offset inside the cluster  */
    uint64_t file_offset; /* BITMAP: byte offset inside $Bitmap        */
    bool set_bits;        /* BITMAP: set (true) or clear (false)       */
    uint32_t len;
    uint8_t *data;        /* owned copy */
} log_write_t;

/* CHKDSK Stages */
typedef enum {
    STAGE_INIT      = 0,
    STAGE_FILES     = 1,  // Verify files (MFT)
    STAGE_INDEXES   = 2,  // Verify indexes
    STAGE_SECURITY  = 3,  // Verify security descriptors
    STAGE_DATA      = 4,  // Verify file data (/r)
    STAGE_FREE      = 5,  // Verify free space (/r)
    STAGE_LOGFILE   = 6,  // $LogFile replay
    STAGE_ORPHANS   = 7   // Orphan recovery
} chkdsk_stage_t;

/* FSCTL sub-function codes (depuis FUN_18005a3dc - 0x901a8) */
typedef enum {
    FSCTL_SUB_VOLUME_CHECK    = 1,
    FSCTL_SUB_MFT_VERIFY      = 2,
    FSCTL_SUB_INDEX_VERIFY    = 3,
    FSCTL_SUB_SECURITY_VERIFY = 4,
    FSCTL_SUB_DATA_VERIFY     = 5,
    FSCTL_SUB_FREE_VERIFY     = 6,
    FSCTL_SUB_LOGFILE_REPLAY  = 7,
    FSCTL_SUB_BADCLUS_SCAN    = 8,
    FSCTL_SUB_FRS_BATCH       = 9,
    FSCTL_SUB_ORPHAN_RECOVER  = 10,
    FSCTL_SUB_BITMAP_FIX      = 11,
    FSCTL_SUB_UPCASE_VERIFY   = 12
} fsctl_subcode_t;

/* ============================================================
 * Structures NTFS basiques (depuis untfs.dll/ntfs.h)
 * ============================================================ */

#pragma pack(push, 1)

/* BIOS Parameter Block (BPB) - offset 0 dans $Boot */
typedef struct {
    uint8_t  jump[3];
    uint64_t oem_id;              // "NTFS    "
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  reserved[3];
    uint16_t unused1;
    uint8_t  media_descriptor;
    uint16_t unused2;
    uint16_t sectors_per_track;
    uint16_t heads;
    uint32_t hidden_sectors;
    uint32_t unused3;
    uint32_t unused4;
    uint64_t total_sectors;       // Volume size in sectors
    uint64_t mft_lcn;             // $MFT start cluster
    uint64_t mftmirr_lcn;         // $MFTMirr start cluster
    int8_t   clusters_per_frs;    // Clusters per FRS (signed: neg = 2^abs)
    uint8_t  reserved_frs[3];
    int8_t   clusters_per_index;  // Clusters per index block (signed)
    uint8_t  reserved_idx[3];
    uint64_t volume_serial;
    uint32_t checksum;
} ntfs_bpb_t;

/* MFT Record Header */
typedef struct {
    uint32_t magic;               // "FILE"
    uint16_t usa_offset;          // Update Sequence Array offset
    uint16_t usa_count;           // USA count (size in words)
    uint64_t lsn;                 // Log Sequence Number
    uint16_t sequence_number;     // Sequence number
    uint16_t hard_link_count;     // Hard link count
    uint16_t first_attr_offset;   // Offset to first attribute
    uint16_t flags;               // Flags (in_use, directory)
    uint32_t bytes_in_use;        // Bytes used in record
    uint32_t bytes_allocated;     // Bytes allocated (usually 1024/4096)
    uint64_t base_record;         // Base record reference (0 if base)
    uint16_t next_attr_id;        // Next attribute ID
    uint16_t align;               // Alignment
    uint32_t record_number;       // This record's number (NTFS 3.1+)
} mft_record_header_t;

/* Attribute Header (common) */
typedef struct {
    uint32_t type;                // Attribute type
    uint32_t length;              // Total length
    uint8_t  non_resident;        // 0 = resident, 1 = non-resident
    uint8_t  name_length;         // Name length (in chars)
    uint16_t name_offset;         // Offset to name
    uint16_t flags;               // Flags (compressed, encrypted, sparse)
    uint16_t instance;            // Instance number
} attr_header_t;

/* Resident Attribute Header */
typedef struct {
    attr_header_t hdr;
    uint32_t value_length;        // Value length
    uint16_t value_offset;        // Offset to value
    uint8_t  flags;               // Indexed flag
    uint8_t  padding;
} attr_resident_t;

/* Non-Resident Attribute Header */
typedef struct {
    attr_header_t hdr;
    uint64_t lowest_vcn;          // Lowest VCN
    uint64_t highest_vcn;         // Highest VCN
    uint16_t mapping_pairs_offset; // Offset to mapping pairs
    uint8_t  compression_unit;    // Compression unit (0 = none)
    uint8_t  padding[5];
    uint64_t allocated_size;      // Allocated size
    uint64_t data_size;           // Actual data size
    uint64_t initialized_size;    // Initialized size
    uint64_t compressed_size;     // Compressed size
} attr_nonresident_t;

/* $STANDARD_INFORMATION */
typedef struct {
    uint64_t creation_time;
    uint64_t last_data_change;
    uint64_t last_mft_change;
    uint64_t last_access_time;
    uint32_t file_attributes;
    uint32_t max_versions;
    uint32_t version_number;
    uint32_t class_id;
    uint32_t owner_id;
    uint32_t security_id;
    uint64_t quota_charged;
    uint64_t usn;
} std_info_t;

/* $FILE_NAME */
typedef struct {
    uint64_t parent_dir;          // Parent directory reference
    uint64_t creation_time;
    uint64_t last_data_change;
    uint64_t last_mft_change;
    uint64_t last_access_time;
    uint64_t allocated_size;
    uint64_t data_size;
    uint32_t file_attributes;
    uint32_t packed_ea_size;      // Packed EA size / reparse tag
    uint8_t  name_length;         // Length in chars
    uint8_t  name_type;           // Namespace (POSIX, Win32, DOS, Win32&DOS)
    uint16_t name[0];             // Unicode name (variable)
} file_name_t;

/* $INDEX_ROOT */
typedef struct {
    uint32_t attr_type;           // Indexed attribute type
    uint32_t collation_rule;      // Collation rule
    uint32_t index_block_size;    // Index block size (clusters)
    uint8_t  clusters_per_block;  // Clusters per index block
    uint8_t  padding[3];
    // Followed by index entries...
} index_root_t;

/* Index Entry Header */
typedef struct {
    uint64_t mft_reference;       // File reference
    uint16_t length;              // This entry length
    uint16_t key_length;          // Key length
    uint16_t flags;               // Flags (has_subnode, last)
    uint16_t padding;
    // Key follows (variable)
    // Data follows (variable)
} index_entry_t;

/* $BITMAP attribute data = raw bits */

#pragma pack(pop)

/* ============================================================
 * Context principal linchkdsk
 * ============================================================ */

typedef struct linchkdsk_ctx {
    /* Device & Volume */
    char *device_path;
    int device_fd;                // Buffered fd for metadata / BPB
    int scan_fd;                  // O_DIRECT fd for cluster scans
    ntfs_volume *vol;             // libntfs-3g volume
    
    /* Volume geometry (depuis BPB + ntfs3 ioctl) */
    ntfs_bpb_t bpb;
    struct ntfs_volume_data vd;
    uint32_t bytes_per_sector;
    uint32_t bytes_per_cluster;
    uint32_t bytes_per_cluster_bits;
    uint32_t bytes_per_frs;
    uint64_t total_clusters;
    uint64_t mft_lcn;
    uint64_t mft_size_clusters;
    uint64_t mftmirr_lcn;
    uint64_t volume_serial;

    /* Raw (libntfs-independent) driver */
    bool raw_ready;
    uint8_t *scratch_rec;         /* bytes_per_frs scratch for record RMW */
    raw_run_t *mft_runs;
    size_t mft_run_count;
    raw_run_t *logfile_runs;
    size_t logfile_run_count;
    raw_run_t *bitmap_runs;
    size_t bitmap_run_count;
    raw_run_t *badclus_runs;
    size_t badclus_run_count;

    /* $LogFile redo plan (validated before any write) */
    log_write_t *log_writes;
    size_t log_write_count;
    size_t log_write_capacity;
    log_write_t *log_undos;
    size_t log_undo_count;
    size_t log_undo_capacity;

    /* Repair options */
    chkdsk_level_t fix_level;
    bool verbose;
    bool force_dismount;
    bool skip_index_check;
    bool skip_cycles_check;
    bool bad_clusters_only;
    bool volume_readonly;         // mount had to fall back to read-only
    bool allow_log_replay;        // --replay: actually apply the redo plan
    bool allow_secure_rebuild;    // --secure-rebuild: re-add $SII/$SDH entries
    uint32_t undo_transactions;   // --undo N: undo latest N transaction sets
    bool journal_replayed;        // redo applied and journal marked clean
    /* Set of MFT records referenced by some directory index ($I30). */
    uint64_t *ref_set;
    size_t ref_set_mask;
    size_t ref_set_count;
    bool ref_set_ready;
    uint64_t logfile_size;        // /l:size
    
    /* Progress tracking */
    chkdsk_stage_t current_stage;
    uint64_t stage_current;
    uint64_t stage_total;
    FILE *log_file;
    
    /* Repair state */
    uint64_t *bad_clusters;       // Array of bad LCNs
    size_t bad_cluster_count;
    size_t bad_cluster_capacity;
    
    /* Bitmaps */
    uint8_t *volume_bitmap;       // $Bitmap from disk
    uint8_t *computed_bitmap;     // Computed from MFT walk
    uint64_t bitmap_size_bits;
    bool bitmap_compute_complete; // computed from every attribute runlist
    
    /* $LogFile context */
    struct logfile_ctx *logfile_ctx;
    
    /* MFT verification state */
    struct mft_verify_ctx *mft_ctx;
    
    /* Statistics */
    uint64_t files_processed;
    uint64_t files_repaired;
    uint64_t indexes_repaired;
    uint64_t bad_clusters_found;
    uint64_t bad_clusters_recovered;
    uint64_t orphans_recovered;
    uint64_t clusters_freed;
    
    /* Error tracking */
    int error_count;
    int warning_count;
} linchkdsk_ctx_t;

/* True only for the levels that are allowed to modify the volume.
 * /scan, /offlinescan, /spotfix and the verify levels are read-only. */
static inline bool chkdsk_can_write(const linchkdsk_ctx_t *ctx)
{
    if (ctx->volume_readonly)
        return false;
    return ctx->fix_level == CHKDSK_LEVEL_FIX ||
           ctx->fix_level == CHKDSK_LEVEL_R_FIX;
}



/* ============================================================
 * Prototypes API publique
 * ============================================================ */

/* Main entry */
int linchkdsk_run(linchkdsk_ctx_t *ctx);

/* Context management */
linchkdsk_ctx_t *linchkdsk_ctx_create(const char *device, chkdsk_level_t level);
void linchkdsk_ctx_destroy(linchkdsk_ctx_t *ctx);

/* Raw driver (works without mounting, required for dirty journals) */
int raw_init(linchkdsk_ctx_t *ctx);
int raw_read_mft_record(linchkdsk_ctx_t *ctx, uint64_t recno, void *buf);
int raw_read_logfile(linchkdsk_ctx_t *ctx, uint64_t offset, void *buf, uint32_t len);
int raw_write_mft_record(linchkdsk_ctx_t *ctx, uint64_t recno, const void *buf);
int raw_write_logfile(linchkdsk_ctx_t *ctx, uint64_t offset, const void *buf, uint32_t len);
int raw_read_bitmap(linchkdsk_ctx_t *ctx, uint64_t offset, void *buf, uint32_t len);
int raw_write_bitmap(linchkdsk_ctx_t *ctx, uint64_t offset, const void *buf, uint32_t len);
int raw_decompress_runs(const uint8_t *mp, uint32_t mp_len, uint64_t first_vcn,
                        raw_run_t **out, size_t *count);
int raw_encode_runs(const raw_run_t *runs, size_t count,
                    uint8_t *out, size_t out_cap);
int raw_read_record_logical(linchkdsk_ctx_t *ctx, uint64_t recno, void *buf);
int raw_write_record_logical(linchkdsk_ctx_t *ctx, uint64_t recno, const void *buf);
int raw_get_data_runs(linchkdsk_ctx_t *ctx, uint64_t recno, const char *stream,
                      raw_run_t **runs, size_t *count);
int raw_set_data_runs(linchkdsk_ctx_t *ctx, uint64_t recno, const char *stream,
                      const raw_run_t *runs, size_t count,
                      bool update_allocated_size);
int raw_find_owner(linchkdsk_ctx_t *ctx, uint64_t lcn,
                   uint64_t *recno, uint64_t *vcn);
int raw_mft_vcn_to_lcn(linchkdsk_ctx_t *ctx, uint64_t vcn, uint64_t *lcn);
void raw_dump_runs(linchkdsk_ctx_t *ctx, const char *name,
                   const raw_run_t *runs, size_t count);

/* Volume operations */
int linchkdsk_open_volume(linchkdsk_ctx_t *ctx);
int linchkdsk_close_volume(linchkdsk_ctx_t *ctx);
int linchkdsk_read_bpb(linchkdsk_ctx_t *ctx);

/* Stage functions */
int stage0_init(linchkdsk_ctx_t *ctx);
int stage1_verify_files(linchkdsk_ctx_t *ctx);
int stage2_verify_indexes(linchkdsk_ctx_t *ctx);
int stage3_verify_security(linchkdsk_ctx_t *ctx);
int stage4_verify_data(linchkdsk_ctx_t *ctx);
int stage5_verify_free(linchkdsk_ctx_t *ctx);
int stage6_logfile_replay(linchkdsk_ctx_t *ctx);
int stage7_orphan_recovery(linchkdsk_ctx_t *ctx);

/* Utilities */
void linchkdsk_progress(linchkdsk_ctx_t *ctx, const char *fmt, ...);
void linchkdsk_error(linchkdsk_ctx_t *ctx, const char *fmt, ...);
void linchkdsk_warning(linchkdsk_ctx_t *ctx, const char *fmt, ...);
void linchkdsk_info(linchkdsk_ctx_t *ctx, const char *fmt, ...);

/* Bitmap operations */
int bitmap_load_volume(linchkdsk_ctx_t *ctx);
int bitmap_compute_from_mft(linchkdsk_ctx_t *ctx);
int bitmap_reconcile(linchkdsk_ctx_t *ctx);
int bitmap_write_volume(linchkdsk_ctx_t *ctx);

/* MFT walk callback */
typedef int (*mft_walk_cb_t)(linchkdsk_ctx_t *ctx, MFT_REF ref, 
                              const mft_record_header_t *rec, void *priv);
int mft_walk(linchkdsk_ctx_t *ctx, mft_walk_cb_t cb, void *priv);

/* Index walk callback */
typedef int (*index_walk_cb_t)(linchkdsk_ctx_t *ctx, MFT_REF dir_ref,
                                const index_entry_t *entry, void *priv);
int index_walk(linchkdsk_ctx_t *ctx, MFT_REF dir_ref, index_walk_cb_t cb, void *priv);
int index_walk_named(linchkdsk_ctx_t *ctx, MFT_REF dir_ref, const char *index_name,
                     index_walk_cb_t cb, void *priv);

/* Bitmap operations (from bitmap.c) */
int bitmap_mark_bad(linchkdsk_ctx_t *ctx, uint64_t lcn, uint32_t count);
int bitmap_find_free(linchkdsk_ctx_t *ctx, uint64_t count, uint64_t *start_lcn);

/* Bad cluster operations (from badclus.c) */
int badclus_scan_allocated(linchkdsk_ctx_t *ctx);
int badclus_scan_free(linchkdsk_ctx_t *ctx);
int badclus_recover(linchkdsk_ctx_t *ctx, uint64_t lcn);
int badclus_update_file(linchkdsk_ctx_t *ctx);
int badclus_mark_lcn_raw(linchkdsk_ctx_t *ctx, uint64_t lcn);
int badclus_relocate(linchkdsk_ctx_t *ctx, uint64_t lcn);

/* MFT repair */
int mft_repair_record(linchkdsk_ctx_t *ctx, ntfs_inode *ni, uint64_t record_num);
int mft_repair_raw_record(linchkdsk_ctx_t *ctx, ntfs_attr *mft_raw,
                          uint64_t record_num, uint8_t *rec);
int mft_find_orphans(linchkdsk_ctx_t *ctx);
int refset_init(linchkdsk_ctx_t *ctx, uint64_t max_items);
void refset_add(linchkdsk_ctx_t *ctx, uint64_t num);
bool refset_contains(linchkdsk_ctx_t *ctx, uint64_t num);

/* Index rebuild */
int index_rebuild(linchkdsk_ctx_t *ctx, MFT_REF dir_ref);
int index_rebuild_full(linchkdsk_ctx_t *ctx, MFT_REF dir_ref);
int index_remove_dangling(linchkdsk_ctx_t *ctx, ntfs_inode *dir_ni,
                          const uint8_t *key, uint32_t key_len);
int index_verify_bitmap(linchkdsk_ctx_t *ctx, ntfs_inode *dir_ni);

/* Security */
int volume_clear_dirty(linchkdsk_ctx_t *ctx);
int volume_set_dirty(linchkdsk_ctx_t *ctx);
int secure_rebuild_indexes(linchkdsk_ctx_t *ctx);

/* LogFile: init (validate restart area) and stage 6 entry point */
int logfile_init(linchkdsk_ctx_t *ctx);

/* Volume I/O helpers */
int linchkdsk_read_clusters(linchkdsk_ctx_t *ctx, uint64_t lcn, uint32_t count, void *buf);
int linchkdsk_write_clusters(linchkdsk_ctx_t *ctx, uint64_t lcn, uint32_t count, const void *buf);
ntfs_attr *linchkdsk_attr_open(linchkdsk_ctx_t *ctx, MFT_REF mref, uint32_t type,
                                const char *name, uint32_t name_len);
int linchkdsk_attr_read(ntfs_attr *attr, uint64_t offset, uint8_t *buf, uint32_t size);
void linchkdsk_attr_close(ntfs_attr *attr);

/* Stage 0 helpers */
int attrdef_load(linchkdsk_ctx_t *ctx);
int volume_check_dirty(linchkdsk_ctx_t *ctx);
int boot_verify_backup(linchkdsk_ctx_t *ctx);
int badclus_load(linchkdsk_ctx_t *ctx);
int secure_verify(linchkdsk_ctx_t *ctx);
int upcase_load(linchkdsk_ctx_t *ctx);
void extend_verify(linchkdsk_ctx_t *ctx);

/* Stage callbacks */
int mft_verify_frs(linchkdsk_ctx_t *ctx, MFT_REF ref, const mft_record_header_t *rec, void *priv);
int stage1_verify_callback(linchkdsk_ctx_t *ctx, MFT_REF ref, const mft_record_header_t *rec, void *priv);
int stage2_index_callback(linchkdsk_ctx_t *ctx, MFT_REF dir_ref, const index_entry_t *entry, void *priv);
void verify_data_runs(linchkdsk_ctx_t *ctx, ntfs_inode *ni, ntfs_attr *data);

/* Index internals */
struct index_verify_ctx;
int index_verify_node(linchkdsk_ctx_t *ctx, ntfs_inode *dir_ni, ntfs_attr *idx_attr,
                      struct index_verify_ctx *ivc, index_walk_cb_t cb, void *priv, int depth);
int index_recurse_allocation(linchkdsk_ctx_t *ctx, ntfs_inode *dir_ni, uint64_t vcn,
                             struct index_verify_ctx *ivc, index_walk_cb_t cb, void *priv, int depth,
                             uint32_t block_size);
bool index_compare_entries(const index_entry_t *a, const index_entry_t *b, uint32_t collation);

/* Stage 7 helpers */
MFT_REF orphan_create_found_dir(linchkdsk_ctx_t *ctx);
bool orphan_parent_references_child(linchkdsk_ctx_t *ctx, uint64_t parent_num, uint64_t child_num);
int orphan_move_to_found(linchkdsk_ctx_t *ctx, uint64_t file_num, MFT_REF found_dir);
int orphan_test_unlink(linchkdsk_ctx_t *ctx, const char *path);

/* Progress helpers */
void linchkdsk_stage_start(linchkdsk_ctx_t *ctx, chkdsk_stage_t stage, uint64_t total);
void linchkdsk_stage_update(linchkdsk_ctx_t *ctx, uint64_t current, const char *fmt, ...);
void linchkdsk_stage_done(linchkdsk_ctx_t *ctx);
void mft_ref_str(char *buf, size_t size, MFT_REF ref);
void hex_dump(linchkdsk_ctx_t *ctx, const void *data, size_t len, uint64_t offset);
char *ntfs_name_to_utf8(const uint16_t *unicode, uint32_t len);

/* Bitmap bit helpers */
void bitmap_set_bit(uint8_t *bmp, uint64_t bit);
void bitmap_clear_bit(uint8_t *bmp, uint64_t bit);
bool bitmap_test_bit(const uint8_t *bmp, uint64_t bit);

#endif /* LINCHKDSK_H */