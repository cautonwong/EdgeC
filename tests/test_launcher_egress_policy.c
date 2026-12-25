#include <arpa/inet.h>
#include <cmocka.h>
#include <netinet/in.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>

#include "edgeos/app_manifest.h"
#include "egress_broker.h"

static int _v4(const char *text, struct sockaddr_in *out) {
    memset(out, 0, sizeof(*out));
    out->sin_family = AF_INET;
    return inet_pton(AF_INET, text, &out->sin_addr);
}

static int _v6(const char *text, struct sockaddr_in6 *out) {
    memset(out, 0, sizeof(*out));
    out->sin6_family = AF_INET6;
    return inet_pton(AF_INET6, text, &out->sin6_addr);
}

static void test_ipv4_address_classes(void **state) {
    (void)state;
    struct sockaddr_in addr;
    const struct {
        const char *ip;
        int allowed;
        int allowed_loopback;
    } cases[] = {
        {"127.0.0.1", 0, 1},
        {"127.255.255.254", 0, 1},
        {"0.0.0.0", 0, 0},
        {"0.1.2.3", 0, 0},
        {"169.254.169.254", 0, 0},
        {"10.0.0.1", 0, 0},
        {"172.16.0.1", 0, 0},
        {"172.31.255.255", 0, 0},
        {"172.32.0.1", 1, 1},
        {"192.168.0.1", 0, 0},
        {"100.64.0.1", 0, 0},
        {"100.127.255.255", 0, 0},
        {"100.128.0.1", 1, 1},
        {"192.0.0.1", 0, 0},
        {"192.0.2.1", 0, 0},
        {"198.18.0.1", 0, 0},
        {"198.19.255.255", 0, 0},
        {"198.20.0.1", 1, 1},
        {"198.51.100.1", 0, 0},
        {"203.0.113.1", 0, 0},
        {"223.255.255.255", 1, 1},
        {"224.0.0.1", 0, 0},
        {"239.255.255.255", 0, 0},
        {"240.0.0.1", 0, 0},
        {"255.255.255.255", 0, 0},
        {"8.8.8.8", 1, 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        assert_int_equal(_v4(cases[i].ip, &addr), 1);
        assert_int_equal(
            launcher_egress_addr_allowed((struct sockaddr *)&addr, sizeof(addr), 0),
            cases[i].allowed);
        assert_int_equal(
            launcher_egress_addr_allowed((struct sockaddr *)&addr, sizeof(addr), 1),
            cases[i].allowed_loopback);
    }
}

static void test_ipv6_and_mapped_addresses(void **state) {
    (void)state;
    struct sockaddr_in6 addr;
    const struct {
        const char *ip;
        int allowed;
        int allowed_loopback;
    } cases[] = {
        {"::", 0, 0},
        {"::1", 0, 1},
        {"fe80::1", 0, 0},
        {"fc00::1", 0, 0},
        {"fd12::1", 0, 0},
        {"ff02::1", 0, 0},
        {"fec0::1", 0, 0},
        {"::8.8.8.8", 0, 0},
        {"::127.0.0.1", 0, 0},
        {"64:ff9b::8.8.8.8", 0, 0},
        {"64:ff9b:1::1", 0, 0},
        {"64:ff9b:1:abcd::1", 0, 0},
        {"::ffff:0:8.8.8.8", 0, 0},
        {"100::1", 0, 0},
        {"2001::1", 0, 0},
        {"2001:db8::1", 0, 0},
        {"2002:c000:0201::1", 0, 0},
        {"2001:4860:4860::8888", 1, 1},
        {"::ffff:127.0.0.1", 0, 1},
        {"::ffff:10.0.0.1", 0, 0},
        {"::ffff:169.254.169.254", 0, 0},
        {"::ffff:192.168.1.1", 0, 0},
        {"::ffff:8.8.8.8", 1, 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        assert_int_equal(_v6(cases[i].ip, &addr), 1);
        assert_int_equal(
            launcher_egress_addr_allowed((struct sockaddr *)&addr, sizeof(addr), 0),
            cases[i].allowed);
        assert_int_equal(
            launcher_egress_addr_allowed((struct sockaddr *)&addr, sizeof(addr), 1),
            cases[i].allowed_loopback);
    }
}

static void test_egress_host_port_policy(void **state) {
    (void)state;
    assert_true(app_manifest_egress_entry_valid("api.example.com"));
    assert_true(app_manifest_egress_entry_valid("api.example.com:443"));
    assert_true(app_manifest_egress_entry_valid("api.example.com:8883"));
    assert_true(app_manifest_egress_entry_valid("127.0.0.1:502"));
    assert_false(app_manifest_egress_entry_valid("api.example.com:0"));
    assert_false(app_manifest_egress_entry_valid("api.example.com:65536"));
    assert_false(app_manifest_egress_entry_valid("api.example.com:"));
    assert_false(app_manifest_egress_entry_valid("api.example.com:abc"));
    assert_false(app_manifest_egress_entry_valid("api.example.com:0443"));
    assert_false(app_manifest_egress_entry_valid("api.example.com:01"));
    assert_false(app_manifest_egress_entry_valid("api.example.com:443:1"));
    assert_false(app_manifest_egress_entry_valid("*.example.com"));
    assert_false(app_manifest_egress_entry_valid("api.example.com,evil.example.com"));

    assert_true(launcher_egress_policy_allows("api.example.com", "api.example.com", 443));
    assert_false(launcher_egress_policy_allows("api.example.com", "api.example.com", 80));
    assert_false(launcher_egress_policy_allows("api.example.com", "api.example.com", 502));
    assert_true(launcher_egress_policy_allows("api.example.com:8883", "api.example.com", 8883));
    assert_false(launcher_egress_policy_allows("api.example.com:8883", "api.example.com", 443));
    assert_true(launcher_egress_policy_allows("localhost:28443,api.example.com:80", "localhost",
                                              28443));
    assert_true(launcher_egress_policy_allows("localhost:28443,api.example.com:80",
                                              "api.example.com", 80));
    assert_false(launcher_egress_policy_allows("localhost:28443,api.example.com:80", "localhost",
                                               80));
    assert_true(app_manifest_egress_entry_matches("api.example.com", "api.example.com", 443));
    assert_false(app_manifest_egress_entry_matches("api.example.com", "api.example.com", 80));
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_ipv4_address_classes),
        cmocka_unit_test(test_ipv6_and_mapped_addresses),
        cmocka_unit_test(test_egress_host_port_policy),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
