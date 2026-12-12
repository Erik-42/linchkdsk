/*
 * Unit tests for the raw NTFS helpers (mapping pairs decompression).
 */

#include "linchkdsk.h"
#include "compat.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

static void test_single_run(void)
{
    /* header 0x11: 1 length byte, 1 offset byte; len=7, delta=+4 */
    const uint8_t mp[] = { 0x11, 0x07, 0x04, 0x00 };
    raw_run_t *runs = NULL;
    size_t n = 0;

    assert(raw_decompress_runs(mp, sizeof(mp), 0, &runs, &n) == 0);
    assert(n == 1);
    assert(runs[0].vcn == 0);
    assert(runs[0].lcn == 4);
    assert(runs[0].len == 7);
    free(runs);
    printf("test_single_run: PASSED\n");
}

static void test_multi_run(void)
{
    /* run 0: len 7 @ lcn 4; run 1: len 16, delta +0x100 => lcn 0x104 */
    const uint8_t mp[] = {
        0x11, 0x07, 0x04,
        0x21, 0x10, 0x00, 0x01,
        0x00
    };
    raw_run_t *runs = NULL;
    size_t n = 0;

    assert(raw_decompress_runs(mp, sizeof(mp), 0, &runs, &n) == 0);
    assert(n == 2);
    assert(runs[1].vcn == 7);
    assert(runs[1].lcn == 0x104);
    assert(runs[1].len == 16);
    free(runs);
    printf("test_multi_run: PASSED\n");
}

static void test_sparse_and_negative(void)
{
    /* lcn 10 len 5; sparse len 3; then delta -5 => lcn 5 len 2 */
    const uint8_t mp[] = {
        0x11, 0x05, 0x0a,
        0x01, 0x03,
        0x11, 0x02, 0xfb,
        0x00
    };
    raw_run_t *runs = NULL;
    size_t n = 0;

    assert(raw_decompress_runs(mp, sizeof(mp), 0, &runs, &n) == 0);
    assert(n == 3);
    assert(runs[0].lcn == 10);
    assert(runs[1].lcn == RAW_LCN_HOLE);
    assert(runs[1].vcn == 5 && runs[1].len == 3);
    assert(runs[2].vcn == 8 && runs[2].lcn == 5 && runs[2].len == 2);
    free(runs);
    printf("test_sparse_and_negative: PASSED\n");
}

static void test_reject_truncated(void)
{
    const uint8_t mp[] = { 0x21, 0x10 };   /* claims 2 len + 2 offset bytes */
    raw_run_t *runs = NULL;
    size_t n = 0;
    assert(raw_decompress_runs(mp, sizeof(mp), 0, &runs, &n) == -1);
    printf("test_reject_truncated: PASSED\n");
}

static void test_encode_roundtrip(void)
{
    raw_run_t runs[3] = {
        { .vcn = 0,  .lcn = 4,            .len = 7  },
        { .vcn = 7,  .lcn = 0x104,        .len = 16 },
        { .vcn = 23, .lcn = RAW_LCN_HOLE, .len = 3  },
    };
    uint8_t mp[64];
    int n = raw_encode_runs(runs, 3, mp, sizeof(mp));
    assert(n > 0);

    raw_run_t *dec = NULL;
    size_t count = 0;
    assert(raw_decompress_runs(mp, (uint32_t)n, 0, &dec, &count) == 0);
    assert(count == 3);
    for (size_t i = 0; i < 3; i++) {
        assert(dec[i].vcn == runs[i].vcn);
        assert(dec[i].lcn == runs[i].lcn);
        assert(dec[i].len == runs[i].len);
    }
    free(dec);
    printf("test_encode_roundtrip: PASSED\n");
}

int main(void)
{
    printf("Running raw tests...\n\n");
    test_single_run();
    test_multi_run();
    test_sparse_and_negative();
    test_reject_truncated();
    test_encode_roundtrip();
    printf("\nAll tests PASSED!\n");
    return 0;
}
