/*
 * Unit tests for $LogFile on-disk structures
 */

#include "linchkdsk.h"
#include "compat.h"
#include "ntfs_types.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

/* Offsets and sizes must match the NTFS on-disk layout. */
static void test_struct_sizes()
{
    assert(sizeof(ntfs_restart_page_t) == 32);
    assert(sizeof(ntfs_restart_area_t) == 48);
    assert(sizeof(ntfs_log_client_t) == 160);
    assert(sizeof(ntfs_record_page_t) == 40);
    assert(sizeof(ntfs_log_record_t) == LOG_RECORD_FIXED_SZ);
    assert(sizeof(ntfs_bitmap_action_t) == 8);
    printf("test_struct_sizes: PASSED\n");
}

static void test_restart_page()
{
    uint8_t buf[sizeof(ntfs_restart_page_t)];
    memset(buf, 0, sizeof(buf));
    ntfs_restart_page_t *rp = (ntfs_restart_page_t *)buf;

    rp->magic = cpu_to_le32(LOGFILE_RSTR_MAGIC);
    rp->usa_ofs = cpu_to_le16(0x1e);
    rp->usa_count = cpu_to_le16(9);
    rp->log_page_size = cpu_to_le32(4096);
    rp->restart_area_offset = cpu_to_le16(0x30);
    rp->major_ver = 1;
    rp->minor_ver = 1;

    assert(le32_to_cpu(rp->magic) == LOGFILE_RSTR_MAGIC);
    assert(le16_to_cpu(rp->log_page_size) == 4096);
    assert(le16_to_cpu(rp->restart_area_offset) == 0x30);
    printf("test_restart_page: PASSED\n");
}

static void test_record_offsets()
{
    uint8_t buf[LOG_RECORD_FIXED_SZ];
    memset(buf, 0, sizeof(buf));
    ntfs_log_record_t *rec = (ntfs_log_record_t *)buf;

    rec->this_lsn = cpu_to_le64(0x1122334455667788ULL);
    rec->record_type = cpu_to_le32(LOG_STANDARD);
    rec->redo_operation = cpu_to_le16(LOG_OP_UPDATE_NONRESIDENT_VALUE);
    rec->redo_offset = cpu_to_le16(LOG_RECORD_FIXED_SZ);
    rec->redo_length = cpu_to_le16(16);
    rec->lcns_to_follow = cpu_to_le16(1);
    rec->record_offset = cpu_to_le16(0x200);

    /* Field offsets are part of the ABI. */
    assert((uint8_t *)&rec->this_lsn - buf == 0x00);
    assert((uint8_t *)&rec->record_type - buf == 0x20);
    assert((uint8_t *)&rec->redo_operation - buf == 0x30);
    assert((uint8_t *)&rec->redo_offset - buf == 0x34);
    assert((uint8_t *)&rec->undo_offset - buf == 0x38);
    assert((uint8_t *)&rec->lcns_to_follow - buf == 0x3e);
    assert((uint8_t *)&rec->record_offset - buf == 0x40);
    assert((uint8_t *)&rec->target_vcn - buf == 0x48);

    assert(le64_to_cpu(rec->this_lsn) == 0x1122334455667788ULL);
    assert(le16_to_cpu(rec->redo_operation) == LOG_OP_UPDATE_NONRESIDENT_VALUE);
    printf("test_record_offsets: PASSED\n");
}

static void test_lsn_offset()
{
    /* 18 sequence bits for a 1 MiB journal */
    uint64_t lsn = 0x1234567890ULL;
    uint64_t off = (uint64_t)ntfs_lsn_to_file_offset(lsn, 18);
    assert(off == (lsn & ((1ULL << 18) - 1)));
    printf("test_lsn_offset: PASSED\n");
}

int main()
{
    printf("Running logfile tests...\n\n");

    test_struct_sizes();
    test_restart_page();
    test_record_offsets();
    test_lsn_offset();

    printf("\nAll tests PASSED!\n");
    return 0;
}
