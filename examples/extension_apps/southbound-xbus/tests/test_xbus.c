/**
 * @file test_xbus.c
 * @brief XBus 场景断言套件入口：打印每项 PASS 与计数汇总，失败退出非零。
 */
#include "xbus.h"

#include <stdio.h>
#include <string.h>

int main(void) {
    uint8_t buf[16];
    memset(buf, 0xA5, sizeof(buf));
    size_t off = 3;
    if (xbus_tlv_put(buf, sizeof(buf), &off, 0x55, NULL, 2) != -1 ||
        off != 3) {
        fprintf(stderr, "xbus tlv NULL value must fail without moving off\n");
        return 1;
    }
    for (size_t i = 0; i < sizeof(buf); i++) {
        if (buf[i] != 0xA5) {
            fprintf(stderr, "xbus tlv NULL value must not touch buffer\n");
            return 1;
        }
    }
    if (xbus_tlv_put(buf, sizeof(buf), &off, 0x56, NULL, 0) != 0 ||
        off != 5 || buf[3] != 0x56 || buf[4] != 0 || buf[5] != 0xA5) {
        fprintf(stderr, "xbus tlv empty value must succeed\n");
        return 1;
    }
    int rc = xbus_run_scenarios();
    if (rc != 0) {
        fprintf(stderr, "xbus tests FAILED\n");
        return 1;
    }
    printf("xbus tests OK\n");
    return 0;
}
