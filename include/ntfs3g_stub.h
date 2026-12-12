#ifndef NTFS3G_STUB_H
#define NTFS3G_STUB_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>

#ifdef NTFS3G_STUB

/* Minimal stub types for compilation without libntfs-3g */

typedef struct {
    uint32_t magic;
    uint16_t usa_offset;
    uint16_t usa_count;
    uint64_t lsn;
    uint16_t sequence_number;
    uint16_t hard_link_count;
    uint16_t first_attr_offset;
    uint16_t flags;
    uint32_t bytes_in_use;
    uint32_t bytes_allocated;
    uint64_t base_record;
    uint16_t next_attr_id;
    uint16_t align;
    uint32_t record_number;
} MFT_RECORD;

typedef struct ntfs_volume ntfs_volume;
typedef struct ntfs_bitmap ntfs_bitmap;

typedef struct ntfs_inode {
    uint64_t mft_no;
    MFT_RECORD *mft_rec;
} ntfs_inode;

typedef struct ntfs_attr {
    struct ntfs_inode *ni;
    uint32_t type;
    uint64_t data_size;
    uint64_t allocated_size;
    uint64_t initialized_size;
    unsigned char non_resident;
} ntfs_attr;

#define NTFS_MOUNT_RO 0
#define NTFS_MOUNT_RW 1

typedef uint16_t ntfschar;
#define AT_UNNAMED ((const ntfschar *)NULL)

/* Accessors abstracting libntfs-3g vs stub layouts */
#define NTFS_INODE_MREC(ni)     ((ni)->mft_rec)
#define NTFS_ATTR_IS_NONRES(a)  ((a)->non_resident)
#define NTFS_ATTR_INODE(a)      ((a)->ni)
#define MFT_REC_ATTRS_OFFSET(r) ((r)->first_attr_offset)
#define MFT_REC_BASE(r)         ((r)->base_record)

/* Name helper: no conversion needed in stub */
#define NTFS_NAME_CONV(ascii, buflen) ((ntfschar *)(ascii))

#ifndef ATTR_STANDARD_INFORMATION
#define ATTR_STANDARD_INFORMATION 0x10
#define ATTR_ATTRIBUTE_LIST 0x20
#define ATTR_FILE_NAME 0x30
#define ATTR_OBJECT_ID 0x40
#define ATTR_SECURITY_DESCRIPTOR 0x50
#define ATTR_VOLUME_NAME 0x60
#define ATTR_VOLUME_INFORMATION 0x70
#define ATTR_DATA 0x80
#define ATTR_INDEX_ROOT 0x90
#define ATTR_INDEX_ALLOCATION 0xA0
#define ATTR_BITMAP 0xB0
#define ATTR_REPARSE_POINT 0xC0
#define ATTR_EA_INFORMATION 0xD0
#define ATTR_EA 0xE0
#define ATTR_LOGGED_UTILITY_STREAM 0x100
#endif

static inline ntfs_volume *ntfs_mount(const char *dev, int flags) { (void)dev; (void)flags; return NULL; }
static inline int ntfs_umount(ntfs_volume *vol, bool force) { (void)vol; (void)force; return 0; }
static inline int ntfs_flush(ntfs_volume *vol) { (void)vol; return 0; }

static inline ntfs_inode *ntfs_inode_open(ntfs_volume *vol, unsigned long mft_no) { (void)vol; (void)mft_no; return NULL; }
static inline void ntfs_inode_close(ntfs_inode *ni) { (void)ni; }

static inline ntfs_attr *ntfs_attr_open(ntfs_inode *ni, int type, const char *name, int name_len)
{
    (void)ni; (void)type; (void)name; (void)name_len;
    return NULL;
}
static inline void ntfs_attr_close(ntfs_attr *na) { (void)na; }
static inline ssize_t ntfs_attr_pread(ntfs_attr *na, unsigned long long offset, size_t size, void *buf)
{
    (void)na; (void)offset; (void)size; (void)buf;
    return -1;
}
static inline ssize_t ntfs_attr_pwrite(ntfs_attr *na, unsigned long long offset, size_t size, const void *buf)
{
    (void)na; (void)offset; (void)size; (void)buf;
    return -1;
}

/* Attribute iteration / runlist stubs */
typedef struct { uint32_t type; uint8_t non_resident; } ATTR_RECORD;
typedef struct { int64_t vcn; int64_t lcn; int64_t length; } runlist_element;
typedef struct ntfs_attr_search_ctx { ATTR_RECORD *attr; } ntfs_attr_search_ctx;

#ifndef AT_UNUSED
#define AT_UNUSED 0
#endif
#define LCN_HOLE (-1)

static inline ntfs_attr_search_ctx *ntfs_attr_get_search_ctx(ntfs_inode *ni, MFT_RECORD *m)
{ (void)ni; (void)m; return NULL; }
static inline void ntfs_attr_put_search_ctx(ntfs_attr_search_ctx *c) { (void)c; }
static inline int ntfs_attrs_walk(ntfs_attr_search_ctx *c) { (void)c; return -1; }
static inline runlist_element *ntfs_mapping_pairs_decompress(ntfs_volume *v,
        const ATTR_RECORD *a, runlist_element *rl)
{ (void)v;(void)a;(void)rl; return NULL; }

typedef int BOOL;
typedef struct { uint32_t magic; } RESTART_PAGE_HEADER;
static inline BOOL ntfs_check_logfile(ntfs_attr *na, RESTART_PAGE_HEADER **rp)
{ (void)na; if (rp) *rp = NULL; return 0; }
static inline BOOL ntfs_is_logfile_clean(ntfs_attr *na, void *rp)
{ (void)na; (void)rp; return 1; }
static inline int ntfs_empty_logfile(ntfs_attr *na) { (void)na; return -1; }

static inline int ntfs_link(ntfs_inode *ni, ntfs_inode *dir_ni,
                            const ntfschar *name, uint8_t name_len)
{ (void)ni;(void)dir_ni;(void)name;(void)name_len; return -1; }

static inline ntfs_bitmap *ntfs_bitmap_alloc(ntfs_volume *vol) { (void)vol; return NULL; }
static inline void ntfs_bitmap_free(ntfs_bitmap *bmp) { (void)bmp; }
static inline int ntfs_bitmap_read(ntfs_bitmap *bmp, ntfs_inode *ni) { (void)bmp; (void)ni; return -1; }
static inline int ntfs_bitmap_write(ntfs_bitmap *bmp, ntfs_inode *ni) { (void)bmp; (void)ni; return -1; }

#else

#include <ntfs-3g/volume.h>
#include <ntfs-3g/inode.h>
#include <ntfs-3g/attrib.h>
#include <ntfs-3g/bitmap.h>
#include <ntfs-3g/mft.h>
#include <ntfs-3g/index.h>
#include <ntfs-3g/logfile.h>
#include <ntfs-3g/debug.h>
#include <ntfs-3g/dir.h>

/* Accessors abstracting libntfs-3g vs stub layouts */
#define NTFS_INODE_MREC(ni)     ((ni)->mrec)
#define NTFS_ATTR_IS_NONRES(a)  ((a)->rl != NULL)
#define NTFS_ATTR_INODE(a)      ((a)->ni)
#define MFT_REC_ATTRS_OFFSET(r) ((r)->attrs_offset)
#define MFT_REC_BASE(r)         ((r)->base_mft_record)

/* Convert an ASCII attribute name ("$I30") to ntfschar (UTF-16LE) */
static inline ntfschar *ntfs_name_from_ascii(const char *ascii, ntfschar *buf)
{
    u32 i = 0;
    if (!ascii) return AT_UNNAMED;
    for (; ascii[i] && i < 255; i++)
        buf[i] = (ntfschar)ascii[i];
    buf[i] = 0;
    return buf;
}
#define NTFS_NAME_CONV(ascii, buflen) ntfs_name_from_ascii((ascii), (buflen))

#endif

#endif /* NTFS3G_STUB_H */
