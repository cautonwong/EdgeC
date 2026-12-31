/* Release 构建带 -DNDEBUG，assert() 会被抹成空语句 → 测试变空壳 */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../targets/edgeos-launcher/helper_request.h"
int main(void) {
    helper_request_t r = {1, HELPER_OP_SPAWN_APP, 10001, 10001, HELPER_FLAG_RO_ROOT | HELPER_FLAG_SECCOMP_MINIMAL, "iems-1"};
    assert(helper_request_validate(&r) == 0);
    r.uid = 0; assert(helper_request_validate(&r) < 0); r.uid = 10001;
    r.gid = 999; assert(helper_request_validate(&r) < 0); r.gid = 10001;
    r.op = 99; assert(helper_request_validate(&r) < 0); r.op = HELPER_OP_SPAWN_APP;
    r.flags = 1u << 9; assert(helper_request_validate(&r) < 0);
    r.flags = HELPER_FLAG_SECCOMP_MINIMAL | HELPER_FLAG_SECCOMP_NATIVE;
    assert(helper_request_validate(&r) < 0); r.flags = HELPER_FLAG_RO_ROOT;
    strcpy(r.app_id, "../etc"); assert(helper_request_validate(&r) < 0);
    strcpy(r.app_id, "a/b"); assert(helper_request_validate(&r) < 0);
    strcpy(r.app_id, "-lead"); assert(helper_request_validate(&r) < 0);
    memset(r.app_id, 'a', sizeof(r.app_id)); assert(helper_request_validate(&r) < 0);
    char out[128] = {0};
    if (helper_app_dir("/var/edgeos/apps", "iems-1", out, sizeof(out)) != 0) return 1;
    if (strcmp(out, "/var/edgeos/apps/iems-1") != 0) return 1;
    if (helper_app_dir("/var/../etc", "iems-1", out, sizeof(out)) >= 0) return 1;
    if (helper_app_dir("relative", "iems-1", out, sizeof(out)) >= 0) return 1;
    if (helper_app_dir("/var/edgeos/apps", "..", out, sizeof(out)) >= 0) return 1;
    printf("test_launcher_helper_request: all ok\n");
    return 0;
}
