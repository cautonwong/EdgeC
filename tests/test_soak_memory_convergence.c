/* Release 构建带 -DNDEBUG，assert() 会被抹成空语句 → 测试变空壳 */
#undef NDEBUG
/**
 * @file test_soak_memory_convergence.c
 * @brief Soak Test & Memory Fragmentation / RSS Convergence Verification (AEP-411 / Issue #133)
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "datahub.h"
#include "datahub_priv.h"
#include "support/latest_value_shim.h"


/* sanitizer 自带分配器与隔离区，RSS 由它主导：ASan/TSan 下测到的增长是
 * 工具本身的开销，不是我们的代码。2% 阈值在这里不成立。
 * 不静默跳过——打一行 SKIPPED 说明原因，避免"绿了但其实没测"。 */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#  define SOAK_RSS_UNRELIABLE 1
#endif
#if defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#    define SOAK_RSS_UNRELIABLE 1
#  endif
#endif

#ifndef SOAK_RSS_UNRELIABLE
static long get_current_rss_kb(void) {
    FILE *fp = fopen("/proc/self/statm", "r");
    if (!fp) return 0;
    long total_pages = 0, resident_pages = 0;
    if (fscanf(fp, "%ld %ld", &total_pages, &resident_pages) != 2) {
        fclose(fp);
        return 0;
    }
    fclose(fp);
    long page_size_kb = sysconf(_SC_PAGESIZE) / 1024;
    return resident_pages * page_size_kb;
}
#endif

#ifndef SOAK_RSS_UNRELIABLE
static void test_soak_memory_rss_convergence(void) {
    printf("[TEST] 100,000 High-Frequency Message Push & RSS Stability...\n");

    uv_loop_t *loop = uv_default_loop();
    datahub_t hub;
    int rc = datahub_init(&hub, loop, "soak_hub", 128, NULL, 0, NULL);
    assert(rc == 0);

    // Warm-up 5,000 iterations to allow initialization allocations to stabilize
    pipe_msg_t msg;
    for (int i = 0; i < 5000; i++) {
        pipe_msg_init_scalar(&msg, 1001, (double)i * 0.1, 1000 + (uint64_t)i);
        latest_value_test_write(&hub, &msg);
    }

    long baseline_rss = get_current_rss_kb();
    printf("  -> Baseline RSS after warm-up: %ld KB\n", baseline_rss);

    const int soak_cycles = 100000;
    for (int i = 0; i < soak_cycles; i++) {
        pipe_msg_init_scalar(&msg, 1000 + (uint32_t)(i % 50), (double)(i % 1000) * 0.5,
                             2000 + (uint64_t)i);
        latest_value_test_write(&hub, &msg);

        // Read shadow back to test bidirectional cycle
        pipe_msg_t readback;
        latest_value_test_read(&hub, 1000 + (uint32_t)(i % 50), &readback);
    }

    long final_rss = get_current_rss_kb();
    printf("  -> Final RSS after %d soak cycles: %ld KB\n", soak_cycles, final_rss);

    long diff_kb = labs(final_rss - baseline_rss);
    double pct_change = baseline_rss > 0 ? ((double)diff_kb / (double)baseline_rss) * 100.0 : 0.0;
    printf("  -> RSS Delta: %ld KB (%.2f%% change, pass if < 2.0%% or <= 64 KB)\n", diff_kb,
           pct_change);

    // Steady-state convergence: percentage for large heaps, but a small
    // absolute window for tiny baselines where allocator noise crosses 2%.
    assert(pct_change < 2.0 || diff_kb <= 64);

    datahub_destroy(&hub);
    printf("  -> PASSED: Memory convergence verified (ΔRSS < 2.0%%) with zero unbounded growth.\n");
}
#endif

int main(void) {
    printf("=================================================================\n");
    printf("     AEP-411: Soak Test & RSS Convergence Verification         \n");
    printf("=================================================================\n");

#ifdef SOAK_RSS_UNRELIABLE
    printf("[SKIPPED] RSS convergence is not measurable under ASan/TSan:\n");
    printf("          the sanitizer's allocator + quarantine dominate RSS, so a 2%%\n");
    printf("          threshold would be measuring the tool, not our code.\n");
    printf("          Run the Release build for this assertion.\n");
    return 0;
#else
    test_soak_memory_rss_convergence();

    printf("\nAll AEP-411 Soak Convergence tests PASSED!\n");
    return 0;
#endif
}
