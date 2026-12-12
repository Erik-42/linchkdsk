#ifndef NTFS_TYPES_H
#define NTFS_TYPES_H

#include <stdint.h>

/* ============================================================
 * $LogFile on-disk structures.
 * Layouts copied from <ntfs-3g/logfile.h> (little-endian fields).
 * ============================================================ */

#define LOGFILE_RSTR_MAGIC   0x52545352u  /* "RSTR" restart page      */
#define LOGFILE_RCRD_MAGIC   0x44524352u  /* "RCRD" record page       */
#define LOGFILE_CHKD_MAGIC   0x444b4843u  /* "CHKD" chkdsk-fixed page */

#ifndef LOGFILE_NO_CLIENT
#define LOGFILE_NO_CLIENT    0xffffu
#endif
#define RESTART_VOLUME_IS_CLEAN 0x0002u

#ifndef LOG_RECORD_HEAD_SZ
#define LOG_RECORD_HEAD_SZ   0x30u
#endif
#define LOG_RECORD_FIXED_SZ  0x50u        /* header + undo/redo fields */

/* Record types */
#define LOG_STANDARD         1u
#define LOG_CHECKPOINT       2u

/* Log operation codes */
enum log_opcode {
    LOG_OP_INITIALIZE_FILE_RECORD  = 0,
    LOG_OP_DEALLOCATE_FILE_RECORD  = 1,
    LOG_OP_WRITE_END_OF_FILE_RECORD= 2,
    LOG_OP_CREATE_ATTRIBUTE        = 3,
    LOG_OP_DELETE_ATTRIBUTE        = 4,
    LOG_OP_UPDATE_RESIDENT_VALUE   = 5,
    LOG_OP_UPDATE_NONRESIDENT_VALUE= 6,
    LOG_OP_UPDATE_MAPPING_PAIRS    = 7,
    LOG_OP_DELETE_DIRTY_CLUSTERS   = 8,
    LOG_OP_SET_NEW_ATTRIBUTE_SIZES = 9,
    LOG_OP_ADD_INDEX_ENTRY_ROOT    = 10,
    LOG_OP_DELETE_INDEX_ENTRY_ROOT = 11,
    LOG_OP_ADD_INDEX_ENTRY_ALLOC   = 12,
    LOG_OP_DELETE_INDEX_ENTRY_ALLOC= 13,
    LOG_OP_WRITE_END_OF_INDEX_BUF  = 14,
    LOG_OP_SET_INDEX_ENTRY_VCN_ROOT= 15,
    LOG_OP_SET_INDEX_ENTRY_VCN_ALLOC=16,
    LOG_OP_UPDATE_FILE_NAME_ROOT   = 17,
    LOG_OP_UPDATE_FILE_NAME_ALLOC  = 18,
    LOG_OP_SET_BITS_NONRES_BITMAP  = 19,
    LOG_OP_CLEAR_BITS_NONRES_BITMAP= 20,
    LOG_OP_HOT_FIX                 = 21,
    LOG_OP_END_TOP_LEVEL_ACTION    = 22,
    LOG_OP_PREPARE_TRANSACTION     = 23,
    LOG_OP_COMMIT_TRANSACTION      = 24,
    LOG_OP_FORGET_TRANSACTION      = 25,
    LOG_OP_OPEN_NONRESIDENT_ATTR   = 26,
    LOG_OP_OPEN_ATTRIBUTE_TABLE    = 27,
    LOG_OP_ATTRIBUTE_NAMES_DUMP    = 28,
    LOG_OP_DIRTY_PAGE_TABLE_DUMP   = 29,
    LOG_OP_TRANSACTION_TABLE_DUMP  = 30,
    LOG_OP_UPDATE_RECORD_DATA_ROOT = 31,
    LOG_OP_UPDATE_RECORD_DATA_ALLOC= 32,
};

#pragma pack(push, 1)

typedef struct {
    uint32_t magic;              /* "RSTR" */
    uint16_t usa_ofs;
    uint16_t usa_count;
    uint64_t chkdsk_lsn;
    uint32_t system_page_size;
    uint32_t log_page_size;
    uint16_t restart_area_offset;
    int16_t  minor_ver;
    int16_t  major_ver;
    uint16_t usn;
} ntfs_restart_page_t;           /* 32 bytes */

typedef struct {
    uint64_t current_lsn;
    uint16_t log_clients;
    uint16_t client_free_list;
    uint16_t client_in_use_list;
    uint16_t flags;
    uint32_t seq_number_bits;
    uint16_t restart_area_length;
    uint16_t client_array_offset;
    int64_t  file_size;
    uint32_t last_lsn_data_length;
    uint16_t log_record_header_length;
    uint16_t log_page_data_offset;
    uint32_t restart_log_open_count;
    uint32_t reserved;
} ntfs_restart_area_t;           /* 48 bytes */

typedef struct {
    uint64_t oldest_lsn;
    uint64_t client_restart_lsn;
    uint16_t prev_client;
    uint16_t next_client;
    uint16_t seq_number;
    uint8_t  reserved[6];
    uint32_t client_name_length;
    uint16_t client_name[64];
} ntfs_log_client_t;             /* 160 bytes */

typedef struct {
    uint32_t magic;              /* "RCRD" / "CHKD" */
    uint16_t usa_ofs;
    uint16_t usa_count;
    union {
        uint64_t last_lsn;
        int64_t  file_offset;
    } copy;
    uint32_t flags;
    uint16_t page_count;
    uint16_t page_position;
    uint16_t next_record_offset;
    uint16_t reserved[3];
    uint64_t last_end_lsn;
} ntfs_record_page_t;            /* 40 bytes */

typedef struct {
    uint64_t this_lsn;
    uint64_t client_previous_lsn;
    uint64_t client_undo_next_lsn;
    uint32_t client_data_length;
    uint16_t client_seq_number;
    uint16_t client_index;
    uint32_t record_type;
    uint32_t transaction_id;
    uint16_t log_record_flags;
    uint16_t reserved[3];
    /* offset 0x30 */
    uint16_t redo_operation;
    uint16_t undo_operation;
    uint16_t redo_offset;
    uint16_t redo_length;
    /* offset 0x38: undo/redo detail */
    uint16_t undo_offset;
    uint16_t undo_length;
    uint16_t target_attribute;
    uint16_t lcns_to_follow;
    /* offset 0x40 */
    uint16_t record_offset;
    uint16_t attribute_offset;
    uint16_t cluster_index;
    uint16_t attribute_flags;
    uint64_t target_vcn;
    /* offset 0x50: uint64_t lcn_list[lcns_to_follow] */
} ntfs_log_record_t;

typedef struct {
    uint32_t firstbit;
    uint32_t count;
} ntfs_bitmap_action_t;

#pragma pack(pop)

/* Helpers */
static inline int64_t ntfs_lsn_to_file_offset(uint64_t lsn, uint32_t seq_bits)
{
    if (seq_bits == 0 || seq_bits >= 64)
        return (int64_t)(lsn & 0xFFFFFFFFFFFFULL);
    return (int64_t)(lsn & ((1ULL << seq_bits) - 1));
}

#endif /* NTFS_TYPES_H */
