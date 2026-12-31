#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "net_buf.h"

// 1. 测试基本的内存池分配与释放
static void test_net_buf_pool_basic(void** state) {
    (void)state;
    struct net_buf_pool* pool = net_buf_pool_new(5, 128, 0);
    assert_non_null(pool);

    net_buf_t* buf = net_buf_alloc(pool, 0);
    assert_non_null(buf);
    assert_int_equal(buf->b.size, 128);
    assert_int_equal(buf->b.len, 0);

    net_buf_unref(buf);
    net_buf_pool_unref(pool);
}

// 2. 测试引用计数逻辑
static void test_net_buf_ref_count(void** state) {
    (void)state;
    struct net_buf_pool* pool = net_buf_pool_new(2, 64, 0);
    net_buf_t* buf = net_buf_alloc(pool, 0);

    assert_int_equal(buf->ref, 1);

    net_buf_t* buf2 = net_buf_ref(buf);
    assert_ptr_equal(buf, buf2);
    assert_int_equal(buf->ref, 2);

    net_buf_unref(buf);
    assert_int_equal(buf->ref, 1);

    net_buf_unref(buf2);  // 真正释放回池
    net_buf_pool_unref(pool);
}

// 3. 测试 simple 缓冲区的推入和拉取
static void test_net_buf_simple_ops(void** state) {
    (void)state;
    struct net_buf_pool* pool = net_buf_pool_new(2, 128, 0);
    net_buf_t* buf = net_buf_alloc(pool, 0);

    // Push 4 bytes
    uint32_t val = 0xDEADBEEF;
    net_buf_simple_add_le32(&buf->b, val);
    assert_int_equal(buf->b.len, 4);

    // Pull 4 bytes
    uint32_t read_val = net_buf_simple_pull_le32(&buf->b);
    assert_int_equal(read_val, val);
    assert_int_equal(buf->b.len, 0);

    net_buf_unref(buf);
    net_buf_pool_unref(pool);
}

// 4. 测试空间不足时的安全检查
static void test_net_buf_overflow_protection(void** state) {
    (void)state;
    // 池保留 64 字节头部，80 字节缓冲的可用空间正好是 16
    struct net_buf_pool* pool = net_buf_pool_new(1, 80, 0);
    net_buf_t* buf = net_buf_alloc(pool, 0);
    assert_int_equal(net_buf_simple_tailroom(&buf->b), 16);

    // 写满可用空间；再越界必须返回 NULL 且不推进 len
    void* ptr = net_buf_simple_add(&buf->b, 16);
    assert_non_null(ptr);
    assert_int_equal(buf->b.len, 16);

    assert_null(net_buf_simple_add(&buf->b, 1));
    assert_int_equal(buf->b.len, 16);

    uint8_t extra = 0xAA;
    assert_null(net_buf_simple_add_mem(&buf->b, &extra, 1));
    assert_int_equal(buf->b.len, 16);

    // inline 写接口在空间不足时不得写入内存或崩溃
    net_buf_simple_add_u8(&buf->b, 0xBB);
    net_buf_simple_add_be16(&buf->b, 0x1234);
    net_buf_simple_add_le16(&buf->b, 0x1234);
    net_buf_simple_add_be32(&buf->b, 0x12345678u);
    net_buf_simple_add_le32(&buf->b, 0x12345678u);
    net_buf_simple_add_be64(&buf->b, 0x123456789abcdef0ull);
    assert_int_equal(buf->b.len, 16);

    // NULL 缓冲区安全返回
    assert_null(net_buf_simple_add(NULL, 1));
    assert_null(net_buf_simple_add_mem(NULL, &extra, 1));
    net_buf_simple_add_u8(NULL, 0xCC);

    net_buf_unref(buf);
    net_buf_pool_unref(pool);
}

// 5. 池计数损坏时 alloc 必须失败返回而不是断言中止
static void test_net_buf_alloc_corrupt_count(void** state) {
    (void)state;
    struct net_buf_pool* pool = net_buf_pool_new(1, 64, 0);
    assert_non_null(pool);
    pool->uninit_count = (uint16_t)(pool->buf_count + 1);
    assert_null(net_buf_alloc(pool, 0));
    net_buf_pool_unref(pool);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_net_buf_pool_basic),
        cmocka_unit_test(test_net_buf_ref_count),
        cmocka_unit_test(test_net_buf_simple_ops),
        cmocka_unit_test(test_net_buf_overflow_protection),
        cmocka_unit_test(test_net_buf_alloc_corrupt_count),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
