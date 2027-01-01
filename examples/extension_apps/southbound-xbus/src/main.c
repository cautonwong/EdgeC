/**
 * @file main.c
 * @brief southbound-xbus .eapp 入口骨架（native, ABI v2）。
 *
 * 真设备 I/O 只能经 launcher 授予的 device fd（EDGEC_DEVICE_FDS，fd 4..15）
 * 访问；没有授权时 fail-closed。CI 不跑真 fd，本入口仅支持：
 *   --selftest  跑 loopback 场景套件（与 tests/test_xbus.c 同一套函数）
 *   无参数      检查 EDGEC_DEVICE_FDS 与 fd 有效性，缺失/无效则非零退出
 * 保留的同进程主站逻辑与场景套件一致，但本入口不假装连接了真硬件。
 */
#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "xbus.h"

static int fd_granted_and_valid(void) {
    const char *fds = getenv("EDGEC_DEVICE_FDS");
    if (fds == NULL || fds[0] == '\0') {
        fprintf(stderr,
                "southbound-xbus: fail-closed: EDGEC_DEVICE_FDS is not set; "
                "device_io capability + grant scope is required before any "
                "bus I/O\n");
        return -1;
    }
    /* Parse comma-separated granted fds; at least one must be a live fd. */
    char copy[128];
    if (strlen(fds) >= sizeof(copy)) {
        fprintf(stderr, "southbound-xbus: EDGEC_DEVICE_FDS too long\n");
        return -1;
    }
    strcpy(copy, fds);
    int live = 0;
    char *save = NULL;
    for (char *tok = strtok_r(copy, ",", &save); tok != NULL;
         tok = strtok_r(NULL, ",", &save)) {
        char *end = NULL;
        long fd = strtol(tok, &end, 10);
        if (end == tok || *end != '\0' || fd < 4 || fd > 15) {
            fprintf(stderr, "southbound-xbus: invalid device fd grant %s\n", tok);
            return -1;
        }
        if (fcntl((int)fd, F_GETFD) >= 0) {
            live++;
        }
    }
    if (live == 0) {
        fprintf(stderr,
                "southbound-xbus: fail-closed: granted device fd(s) not open\n");
        return -1;
    }
    printf("southbound-xbus: authorized device fd present; the same master "
           "state machine code runs over it (loopback suite: --selftest)\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0) {
        return xbus_run_scenarios();
    }
    if (argc != 1) {
        fprintf(stderr, "usage: %s [--selftest]\n", argv[0]);
        return 2;
    }
    return fd_granted_and_valid() == 0 ? 0 : 1;
}
