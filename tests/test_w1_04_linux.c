extern int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "edge_atomic_write.h"
#include "edge_product_config.h"
#include "edge_sd_notify.h"

static void test_atomic_write_replaces_and_syncs(void **state) {
    (void)state;
    char path[128];
    snprintf(path, sizeof(path), "/tmp/edgec_atomic_%d.cfg", (int)getpid());
    unlink(path);

    assert_int_equal(edge_atomic_write_file(path, "first", 5, 0640), 0);
    struct stat st;
    assert_int_equal(stat(path, &st), 0);
    assert_int_equal((int)(st.st_mode & 0777), 0640);
    assert_int_equal((int)st.st_size, 5);

    assert_int_equal(edge_atomic_write_file(path, "second!", 7, 0600), 0);
    char buf[16] = {0};
    FILE *file = fopen(path, "rb");
    assert_non_null(file);
    assert_int_equal((int)fread(buf, 1, sizeof(buf) - 1, file), 7);
    fclose(file);
    assert_string_equal(buf, "second!");

    /* A missing parent leaves the old file untouched and the temp removed. */
    char missing[160];
    snprintf(missing, sizeof(missing), "/tmp/edgec_missing_%d/dir/file", (int)getpid());
    assert_int_equal(edge_atomic_write_file(missing, "x", 1, 0644), -1);

    unlink(path);
}

static void test_config_load_and_fail_closed(void **state) {
    (void)state;
    char path[128];
    snprintf(path, sizeof(path), "/tmp/edgec_cfg_%d.json", (int)getpid());

    const char *good =
        "{\"db_path\":\"/var/lib/edgec/iems.db\",\"data_dir\":\"/var/lib/edgec\","
        "\"alarm_lang\":\"zh\"}";
    FILE *file = fopen(path, "wb");
    assert_non_null(file);
    fwrite(good, 1, strlen(good), file);
    fclose(file);

    edge_product_config_t cfg;
    char reason[EDGE_PRODUCT_CONFIG_REASON_MAX];
    assert_int_equal(edge_product_config_load(path, &cfg, reason, sizeof(reason)), 0);
    assert_string_equal(cfg.db_path, "/var/lib/edgec/iems.db");
    assert_string_equal(cfg.data_dir, "/var/lib/edgec");
    assert_string_equal(cfg.alarm_lang, "zh");

    const char *bad_unknown = "{\"db_path\":\"/x\",\"typo_key\":1}";
    file = fopen(path, "wb");
    fwrite(bad_unknown, 1, strlen(bad_unknown), file);
    fclose(file);
    assert_int_equal(edge_product_config_load(path, &cfg, reason, sizeof(reason)), -1);
    assert_non_null(strstr(reason, "unknown config key"));

    const char *bad_type = "{\"db_path\":42}";
    file = fopen(path, "wb");
    fwrite(bad_type, 1, strlen(bad_type), file);
    fclose(file);
    assert_int_equal(edge_product_config_load(path, &cfg, reason, sizeof(reason)), -1);

    const char *bad_json = "{not json";
    file = fopen(path, "wb");
    fwrite(bad_json, 1, strlen(bad_json), file);
    fclose(file);
    assert_int_equal(edge_product_config_load(path, &cfg, reason, sizeof(reason)), -1);

    unlink(path);
    assert_int_equal(edge_product_config_load(path, &cfg, reason, sizeof(reason)), -1);

    const char *argv[] = {"product", "--config", "/etc/edgec/p.json", NULL};
    const char *selected = NULL;
    assert_int_equal(edge_product_config_parse_cli(4, (char *const *)argv, &selected, reason,
                                                   sizeof(reason)),
                     0);
    assert_string_equal(selected, "/etc/edgec/p.json");
    const char *eq_argv[] = {"product", "--config=/etc/edgec/q.json", NULL};
    assert_int_equal(edge_product_config_parse_cli(2, (char *const *)eq_argv, &selected, reason,
                                                   sizeof(reason)),
                     0);
    assert_string_equal(selected, "/etc/edgec/q.json");
    const char *bad_argv[] = {"product", "--config", NULL};
    assert_int_equal(edge_product_config_parse_cli(2, (char *const *)bad_argv, &selected, reason,
                                                   sizeof(reason)),
                     -1);
}

static void test_sd_notify_abstract_socket(void **state) {
    (void)state;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert_true(fd >= 0);
    struct timeval timeout = {.tv_sec = 1, .tv_usec = 0};
    assert_int_equal(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)), 0);
    char name[64];
    snprintf(name, sizeof(name), "edgec_notify_abs_%d", (int)getpid());
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path + 1, name, strlen(name));
    socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + strlen(name));
    assert_int_equal(bind(fd, (struct sockaddr *)&addr, addr_len), 0);
    char env[80];
    snprintf(env, sizeof(env), "@%s", name);
    assert_int_equal(setenv("NOTIFY_SOCKET", env, 1), 0);
    (void)dcu_config_load(0, NULL, NULL, 0);
    assert_int_equal(edge_sd_notify_ready(), 0);
    char buf[64] = {0};
    ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    assert_int_equal((int)n, 7);
    assert_string_equal(buf, "READY=1");
    unsetenv("NOTIFY_SOCKET");
    (void)dcu_config_load(0, NULL, NULL, 0);
    close(fd);
}

static void test_sd_notify_datagram(void **state) {
    (void)state;
    char path[96];
    snprintf(path, sizeof(path), "/tmp/edgec_notify_%d.sock", (int)getpid());
    unlink(path);

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert_true(fd >= 0);
    struct timeval timeout = {.tv_sec = 1, .tv_usec = 0};
    assert_int_equal(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)), 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(path) + 1);
    assert_int_equal(bind(fd, (struct sockaddr *)&addr, addr_len), 0);
    assert_int_equal(setenv("NOTIFY_SOCKET", path, 1), 0);
    (void)dcu_config_load(0, NULL, NULL, 0);

    assert_int_equal(edge_sd_notify_ready(), 0);
    char buf[64] = {0};
    ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    assert_int_equal((int)n, 7);
    assert_string_equal(buf, "READY=1");

    assert_int_equal(edge_sd_notify_watchdog(), 0);
    memset(buf, 0, sizeof(buf));
    n = recv(fd, buf, sizeof(buf) - 1, 0);
    assert_int_equal((int)n, 10);
    assert_string_equal(buf, "WATCHDOG=1");

    unsetenv("NOTIFY_SOCKET");
    (void)dcu_config_load(0, NULL, NULL, 0);
    assert_int_equal(edge_sd_notify_ready(), 0);
    close(fd);
    unlink(path);
}

int main(void) {
    (void)dcu_config_load(0, NULL, NULL, 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_atomic_write_replaces_and_syncs),
        cmocka_unit_test(test_config_load_and_fail_closed),
        cmocka_unit_test(test_sd_notify_datagram),
        cmocka_unit_test(test_sd_notify_abstract_socket),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
