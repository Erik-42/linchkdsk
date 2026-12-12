#ifndef COMPAT_H
#define COMPAT_H

#include <linux/types.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* Linux kernel ntfs3 ioctl definitions
 * Since kernel 5.15: fs/ntfs3/ioctl.c
 * If kernel headers not available, define here
 */

#ifndef _LINUX_NTFS3_H

#define NTFS_IOC_MAGIC 'N'

/* Volume data */
struct ntfs_volume_data {
    __u64 volume_serial_number;
    __u64 number_of_sectors;
    __u64 total_clusters;
    __u64 free_clusters;
    __u64 total_reserved;
    __u32 bytes_per_sector;
    __u32 bytes_per_cluster;
    __u32 bytes_per_file_record_segment;
    __u32 clusters_per_file_record_segment;
    __u32 mft_valid_data_length;
    __u64 mft_start_lcn;
    __u64 mft2_start_lcn;
    __u64 mft_zone_start;
    __u64 mft_zone_end;
};
#define NTFS_IOC_GET_VOLUME_DATA _IOR(NTFS_IOC_MAGIC, 1, struct ntfs_volume_data)

/* File record */
struct ntfs_file_record {
    __u64 file_reference_number;
    __u32 file_record_length;
    __u8  file_record_data[0];
};
#define NTFS_IOC_GET_FILE_RECORD _IOWR(NTFS_IOC_MAGIC, 2, struct ntfs_file_record)

/* Attribute (ioctl payload) */
struct ntfs_attr_ioctl {
    __u64 file_reference_number;
    __u32 attr_type;
    __u16 attr_name_len;
    __u16 flags;
    __u64 vcn;
    __u32 length;
    __u8  data[0];
};
#define NTFS_IOC_GET_ATTR _IOWR(NTFS_IOC_MAGIC, 3, struct ntfs_attr_ioctl)

/* Reparse point */
struct ntfs_reparse_point {
    __u32 reparse_tag;
    __u16 reparse_data_length;
    __u16 reserved;
    __u8  reparse_data[0];
};
#define NTFS_IOC_GET_REPARSE_POINT _IOR(NTFS_IOC_MAGIC, 4, struct ntfs_reparse_point)
#define NTFS_IOC_SET_REPARSE_POINT _IOW(NTFS_IOC_MAGIC, 5, struct ntfs_reparse_point)

/* Allocated ranges */
struct ntfs_allocated_ranges {
    __u64 file_reference_number;
    __u64 start_vcn;
    __u64 vcn_count;
    __u64 ranges[0];  // pairs of (start_vcn, count)
};
#define NTFS_IOC_QUERY_ALLOCATED_RANGES _IOWR(NTFS_IOC_MAGIC, 6, struct ntfs_allocated_ranges)

/* Move file */
struct ntfs_move_file {
    __u64 file_reference_number;
    __u64 start_vcn;
    __u64 target_vcn;
    __u64 vcn_count;
};
#define NTFS_IOC_MOVE_FILE _IOW(NTFS_IOC_MAGIC, 7, struct ntfs_move_file)

/* USN Journal */
struct ntfs_usn_journal {
    __u64 file_reference_number;
    __u64 usn;
    __u32 reason;
    __u32 source_info;
    __u32 security_id;
    __u16 file_name_len;
    __u16 reserved;
    __u8  file_name[0];
};
#define NTFS_IOC_GET_USN_JOURNAL _IOWR(NTFS_IOC_MAGIC, 8, struct ntfs_usn_journal)

/* ============================================================
 * Extensions pour CHKDSK (nouveaux ioctls à proposer au kernel)
 * ============================================================ */

/* CHKDSK Repair operation */
struct ntfs_chkdsk_repair {
    __u32 operation;    // Sub-function code
    __u32 flags;
    __u64 in_param1;
    __u64 in_param2;
    __u64 out_result1;
    __u64 out_result2;
    __u8  data[0];      // Variable input/output data
};
#define NTFS_IOC_CHKDSK_REPAIR _IOWR(NTFS_IOC_MAGIC, 20, struct ntfs_chkdsk_repair)

/* CHKDSK Repair operations */
#define NTFS_CHKDSK_OP_MFT_VERIFY       1
#define NTFS_CHKDSK_OP_INDEX_VERIFY     2
#define NTFS_CHKDSK_OP_SECURITY_VERIFY  3
#define NTFS_CHKDSK_OP_DATA_VERIFY      4
#define NTFS_CHKDSK_OP_FREE_VERIFY      5
#define NTFS_CHKDSK_OP_LOGFILE_REPLAY   6
#define NTFS_CHKDSK_OP_BADCLUS_SCAN     7
#define NTFS_CHKDSK_OP_FRS_BATCH        8
#define NTFS_CHKDSK_OP_ORPHAN_RECOVER   9
#define NTFS_CHKDSK_OP_BITMAP_FIX       10
#define NTFS_CHKDSK_OP_UPCASE_VERIFY    11

/* Get $LogFile */
struct ntfs_log_file {
    __u64 restart_lsn;
    __u64 current_lsn;
    __u32 page_size;
    __u32 page_count;
    __u8  data[0];  // Log pages
};
#define NTFS_IOC_GET_LOG_FILE _IOR(NTFS_IOC_MAGIC, 21, struct ntfs_log_file)

/* Get bad clusters */
struct ntfs_bad_clusters {
    __u64 count;
    __u64 clusters[0];
};
#define NTFS_IOC_GET_BAD_CLUSTERS _IOR(NTFS_IOC_MAGIC, 22, struct ntfs_bad_clusters)

/* Fix bitmap */
struct ntfs_bitmap_fix {
    __u64 start_lcn;
    __u64 count;
    __u8  set_bits[0];  // Bitmap of bits to set/clear
};
#define NTFS_IOC_FIX_BITMAP _IOW(NTFS_IOC_MAGIC, 23, struct ntfs_bitmap_fix)

/* Recover orphans */
struct ntfs_orphan_recovery {
    __u64 found_dir_ref;    // Output: found.xxx directory ref
    __u32 files_recovered;
    __u32 flags;
};
#define NTFS_IOC_RECOVER_ORPHANS _IOWR(NTFS_IOC_MAGIC, 24, struct ntfs_orphan_recovery)

#endif /* _LINUX_NTFS3_H */

/* ============================================================
 * Helpers pour ioctls ntfs3
 * ============================================================ */

#include <sys/ioctl.h>
#include <linux/fs.h>
#include <errno.h>

static inline int ntfs3_ioctl_get_volume_data(int fd, struct ntfs_volume_data *data)
{
    return ioctl(fd, NTFS_IOC_GET_VOLUME_DATA, data);
}

static inline int ntfs3_ioctl_get_file_record(int fd, struct ntfs_file_record *rec)
{
    return ioctl(fd, NTFS_IOC_GET_FILE_RECORD, rec);
}

static inline int ntfs3_ioctl_chkdsk_repair(int fd, struct ntfs_chkdsk_repair *repair)
{
    return ioctl(fd, NTFS_IOC_CHKDSK_REPAIR, repair);
}

/* ============================================================
 * Utilitaires communs
 * ============================================================ */

#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))
#define ALIGN_UP(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((a) - 1))

/* Byte swap (NTFS is little-endian). libntfs-3g provides these too. */
#ifndef le16_to_cpu
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define le16_to_cpu(x) (x)
#define le32_to_cpu(x) (x)
#define le64_to_cpu(x) (x)
#define cpu_to_le16(x) (x)
#define cpu_to_le32(x) (x)
#define cpu_to_le64(x) (x)
#else
#define le16_to_cpu(x) __builtin_bswap16(x)
#define le32_to_cpu(x) __builtin_bswap32(x)
#define le64_to_cpu(x) __builtin_bswap64(x)
#define cpu_to_le16(x) __builtin_bswap16(x)
#define cpu_to_le32(x) __builtin_bswap32(x)
#define cpu_to_le64(x) __builtin_bswap64(x)
#endif
#endif /* le16_to_cpu */

/* Safe allocation */
static inline void *xmalloc(size_t size)
{
    void *p = malloc(size);
    if (!p) {
        fprintf(stderr, "FATAL: Out of memory (%zu bytes)\n", size);
        abort();
    }
    return p;
}

static inline void *xzalloc(size_t size)
{
    void *p = calloc(1, size);
    if (!p) {
        fprintf(stderr, "FATAL: Out of memory (%zu bytes)\n", size);
        abort();
    }
    return p;
}

static inline void *xrealloc(void *ptr, size_t size)
{
    void *p = realloc(ptr, size);
    if (!p && size) {
        fprintf(stderr, "FATAL: Out of memory (%zu bytes)\n", size);
        abort();
    }
    return p;
}

/* Time conversion: Windows FILETIME (100ns since 1601) -> Unix time */
static inline time_t filetime_to_unix(uint64_t ft)
{
    if (ft == 0 || ft == (uint64_t)-1) return 0;
    /* 11644473600 seconds between 1601 and 1970 */
    return (time_t)(ft / 10000000ULL - 11644473600ULL);
}

static inline uint64_t unix_to_filetime(time_t t)
{
    return (uint64_t)(t + 11644473600ULL) * 10000000ULL;
}

/* MFT reference helpers */
static inline uint64_t mft_ref_pack(uint64_t number, uint16_t sequence)
{
    return (number & 0xFFFFFFFFFFFFULL) | ((uint64_t)sequence << 48);
}

static inline uint64_t mft_ref_number(uint64_t ref)
{
    return ref & 0xFFFFFFFFFFFFULL;
}

static inline uint16_t mft_ref_sequence(uint64_t ref)
{
    return (uint16_t)(ref >> 48);
}

#endif /* COMPAT_H */