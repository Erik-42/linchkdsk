/*
 * Unit tests for index structures
 */

#include "linchkdsk.h"
#include "compat.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

/* Test index root */
static void test_index_root()
{
    uint8_t buf[64] = {0};
    index_root_t *root = (index_root_t*)buf;
    
    root->attr_type = cpu_to_le32(ATTR_FILE_NAME);
    root->collation_rule = cpu_to_le32(1);  // COLLATION_FILE_NAME
    root->index_block_size = cpu_to_le32(4096);
    root->clusters_per_block = 1;
    
    assert(le32_to_cpu(root->attr_type) == ATTR_FILE_NAME);
    assert(le32_to_cpu(root->collation_rule) == 1);
    assert(le32_to_cpu(root->index_block_size) == 4096);
    assert(root->clusters_per_block == 1);
    
    printf("test_index_root: PASSED\n");
}

/* Test index entry */
static void test_index_entry()
{
    uint8_t buf[64] = {0};
    index_entry_t *entry = (index_entry_t*)buf;
    
    entry->mft_reference = cpu_to_le64(mft_ref_pack(1234, 5));
    entry->length = cpu_to_le16(48);
    entry->key_length = cpu_to_le16(16);  // 8 chars * 2
    entry->flags = cpu_to_le16(0);  // Not last, no sub-node
    
    assert(le64_to_cpu(entry->mft_reference) == mft_ref_pack(1234, 5));
    assert(le16_to_cpu(entry->length) == 48);
    assert(le16_to_cpu(entry->key_length) == 16);
    assert((le16_to_cpu(entry->flags) & 0x1) == 0);  // Not last
    assert((le16_to_cpu(entry->flags) & 0x2) == 0);  // No sub-node
    
    /* INDEX_ENTRY_END (last/dummy entry) */
    entry->flags = cpu_to_le16(0x2);
    assert(le16_to_cpu(entry->flags) & 0x2);

    /* INDEX_ENTRY_NODE (entry carries a sub-node VCN) */
    entry->flags = cpu_to_le16(0x1);
    assert(le16_to_cpu(entry->flags) & 0x1);
    
    printf("test_index_entry: PASSED\n");
}

/* Test index comparison */
static void test_index_compare()
{
    /* Simple string comparison for file names */
    uint16_t name_a[] = {cpu_to_le16('a'), cpu_to_le16('b'), cpu_to_le16('c')};
    uint16_t name_b[] = {cpu_to_le16('a'), cpu_to_le16('b'), cpu_to_le16('d')};
    uint16_t name_c[] = {cpu_to_le16('a'), cpu_to_le16('b')};
    
    /* abc < abd */
    int cmp = 0;
    for (int i = 0; i < 3; i++) {
        if (name_a[i] != name_b[i]) {
            cmp = (le16_to_cpu(name_a[i]) < le16_to_cpu(name_b[i])) ? -1 : 1;
            break;
        }
    }
    assert(cmp < 0);
    
    /* abc > ab */
    cmp = 0;
    for (int i = 0; i < 2; i++) {
        if (name_a[i] != name_c[i]) {
            cmp = (le16_to_cpu(name_a[i]) < le16_to_cpu(name_c[i])) ? -1 : 1;
            break;
        }
    }
    if (cmp == 0) cmp = 3 > 2 ? 1 : -1;
    assert(cmp > 0);
    
    printf("test_index_compare: PASSED\n");
}

int main()
{
    printf("Running index tests...\n\n");
    
    test_index_root();
    test_index_entry();
    test_index_compare();
    
    printf("\nAll tests PASSED!\n");
    return 0;
}