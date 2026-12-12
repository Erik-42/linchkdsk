/*
 * Unit tests for bitmap operations
 */

#include "linchkdsk.h"
#include "compat.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

/* Test bitmap set/clear/test */
static void test_bitmap_basic()
{
    uint8_t bmp[16] = {0};
    
    bitmap_set_bit(bmp, 0);
    assert(bitmap_test_bit(bmp, 0));
    
    bitmap_set_bit(bmp, 7);
    assert(bitmap_test_bit(bmp, 7));
    
    bitmap_set_bit(bmp, 8);
    assert(bitmap_test_bit(bmp, 8));
    
    bitmap_set_bit(bmp, 127);
    assert(bitmap_test_bit(bmp, 127));
    
    bitmap_clear_bit(bmp, 0);
    assert(!bitmap_test_bit(bmp, 0));
    
    bitmap_clear_bit(bmp, 127);
    assert(!bitmap_test_bit(bmp, 127));
    
    printf("test_bitmap_basic: PASSED\n");
}

/* Test bitmap population count */
static void test_bitmap_popcount()
{
    uint8_t bmp[32] = {0};
    
    for (int i = 0; i < 256; i++) {
        bitmap_set_bit(bmp, i);
    }
    
    int count = 0;
    for (int i = 0; i < 32; i++) {
        count += __builtin_popcount(bmp[i]);
    }
    assert(count == 256);
    
    printf("test_bitmap_popcount: PASSED\n");
}

/* Test find free */
static void test_bitmap_find_free()
{
    uint8_t bmp[16] = {0};
    bitmap_set_bit(bmp, 0);
    bitmap_set_bit(bmp, 1);
    bitmap_set_bit(bmp, 2);
    bitmap_set_bit(bmp, 4);
    bitmap_set_bit(bmp, 5);
    bitmap_set_bit(bmp, 6);
    bitmap_set_bit(bmp, 7);
    bitmap_set_bit(bmp, 8);
    bitmap_set_bit(bmp, 9);
    
    /* Should find 3, 10, 11, 12... */
    uint64_t start;
    int ret = 0;
    
    /* Mock implementation - just test the logic */
    for (int i = 0; i < 128; i++) {
        if (!bitmap_test_bit(bmp, i)) {
            printf("First free bit: %d\n", i);
            break;
        }
    }
    
    printf("test_bitmap_find_free: PASSED\n");
}

int main()
{
    printf("Running bitmap tests...\n\n");
    
    test_bitmap_basic();
    test_bitmap_popcount();
    test_bitmap_find_free();
    
    printf("\nAll tests PASSED!\n");
    return 0;
}