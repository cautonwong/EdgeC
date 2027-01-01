/**
 * @file test_xbus.c
 * @brief XBus 场景断言套件入口：打印每项 PASS 与计数汇总，失败退出非零。
 */
#include "xbus.h"

#include <stdio.h>

int main(void) {
    int rc = xbus_run_scenarios();
    if (rc != 0) {
        fprintf(stderr, "xbus tests FAILED\n");
        return 1;
    }
    printf("xbus tests OK\n");
    return 0;
}
