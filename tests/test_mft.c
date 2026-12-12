/*
 * Unit tests for MFT structures
 */

#include "linchkdsk.h"
#include "compat.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

/* Test MFT reference packing/unpacking */
static void test_mft_ref()
{
    MFT_REF ref = mft_ref_pack(12345, 678);
    assert(mft_ref_number(ref) == 12345);
    assert(mft_ref_sequence(ref) == 678);
    
    ref = mft_ref_pack(0xFFFFFFFFFFFFULL, 0xFFFF);
    assert(mft_ref_number(ref) == 0xFFFFFFFFFFFFULL);
    assert(mft_ref_sequence(ref) == 0xFFFF);
    
    ref = mft_ref_pack(0, 0);
    assert(mft_ref_number(ref) == 0);
    assert(mft_ref_sequence(ref) == 0);
    
    printf("test_mft_ref: PASSED\n");
}

/* Test FILETIME conversion */
static void test_filetime()
{
    /* Unix epoch = 1970-01-01 = Windows 11644473600 seconds */
    uint64_t ft = unix_to_filetime(0);
    assert(ft == 116444736000000000ULL);
    
    time_t t = filetime_to_unix(ft);
    assert(t == 0);
    
    /* Test round-trip */
    time_t now = 1609459200;  // 2021-01-01
    uint64_t ft2 = unix_to_filetime(now);
    time_t t2 = filetime_to_unix(ft2);
    assert(t2 == now);
    
    printf("test_filetime: PASSED\n");
}

/* Test attribute header parsing */
static void test_attr_header()
{
    /* Resident attribute */
    uint8_t buf[128] = {0};
    attr_resident_t *res = (attr_resident_t*)buf;
    res->hdr.type = cpu_to_le32(ATTR_STANDARD_INFORMATION);
    res->hdr.length = cpu_to_le32(24);
    res->hdr.non_resident = 0;
    res->hdr.name_length = 0;
    res->hdr.name_offset = 0;
    res->hdr.flags = 0;
    res->hdr.instance = cpu_to_le16(1);
    res->value_length = cpu_to_le32(16);
    res->value_offset = cpu_to_le16(16);
    res->flags = 0;
    
    assert(le32_to_cpu(res->hdr.type) == ATTR_STANDARD_INFORMATION);
    assert(le32_to_cpu(res->hdr.length) == 24);
    assert(res->hdr.non_resident == 0);
    assert(le32_to_cpu(res->value_length) == 16);
    assert(le16_to_cpu(res->value_offset) == 16);
    
    /* Non-resident attribute */
    memset(buf, 0, sizeof(buf));
    attr_nonresident_t *nres = (attr_nonresident_t*)buf;
    nres->hdr.type = cpu_to_le32(ATTR_DATA);
    nres->hdr.length = cpu_to_le32(64);
    nres->hdr.non_resident = 1;
    nres->lowest_vcn = cpu_to_le64(0);
    nres->highest_vcn = cpu_to_le64(10);
    nres->mapping_pairs_offset = cpu_to_le16(0x40);
    nres->allocated_size = cpu_to_le64(4096);
    nres->data_size = cpu_to_le64(3500);
    nres->initialized_size = cpu_to_le64(3500);
    nres->compressed_size = cpu_to_le64(4096);
    
    assert(le32_to_cpu(nres->hdr.type) == ATTR_DATA);
    assert(nres->hdr.non_resident == 1);
    assert(le64_to_cpu(nres->lowest_vcn) == 0);
    assert(le64_to_cpu(nres->highest_vcn) == 10);
    assert(le64_to_cpu(nres->data_size) == 3500);
    
    printf("test_attr_header: PASSED\n");
}

int main()
{
    printf("Running MFT tests...\n\n");
    
    test_mft_ref();
    test_filetime();
    test_attr_header();
    
    printf("\nAll tests PASSED!\n");
    return 0;
}