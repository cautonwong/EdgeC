/* Release 构建带 -DNDEBUG，assert() 会被抹成空语句 → 测试变空壳 */
#undef NDEBUG
/**
 * @file test_mcp_server_protocol.c
 * @brief Unit tests for Industrial MCP Transports & Protocol Framing (AEP-506)
 * @copyright (c) 2026 EdgeOS Project. All rights reserved.
 */

#include <assert.h>
#include <cjson/cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <uv.h>

#include "datahub.h"
#include "edgeos/edge_mcp_bus.h"
#include "edgeos/edge_mcp_dispatcher.h"
#include "edgeos/mcp_transport.h"

static void test_stdio_transport_lifecycle(void) {
    printf("[TEST] Testing stdio MCP transport lifecycle...\n");
    uv_loop_t *loop = uv_default_loop();

    edge_mcp_env_t env = {.loop = loop};
    mcp_bus_hub_t *hub = mcp_bus_hub_create(&env);
    assert(hub != NULL);

    mcp_transport_t *stdio_trans = mcp_transport_stdio_create(loop, hub, NULL);
    assert(stdio_trans != NULL);

    stdio_trans->destroy(stdio_trans);
    mcp_bus_hub_destroy(hub);
    printf("  --> stdio transport lifecycle verified successfully!\n");
}

static void stop_loop_cb(uv_timer_t *timer) {
    uv_stop(timer->loop);
}

/* Drive the stdio transport in a child with redirected stdin/stdout so we
 * assert the actual policy result of a tools/call over the real transport. */
static char *run_stdio_request(const char *request, mcp_security_level_t level) {
    int in_pipe[2];
    int out_pipe[2];
    assert(pipe(in_pipe) == 0);
    assert(pipe(out_pipe) == 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(in_pipe[1]);
        close(out_pipe[0]);
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]);
        close(out_pipe[1]);
        uv_loop_t loop;
        if (uv_loop_init(&loop) != 0) _exit(2);
        edge_mcp_env_t env = {.loop = &loop};
        mcp_bus_hub_t *hub = mcp_bus_hub_create(&env);
        if (!hub) _exit(3);
        mcp_security_context_t sec = {.client_id = "stdio-test",
                                      .operator_id = "op",
                                      .role_level = level};
        mcp_transport_t *trans = mcp_transport_stdio_create(&loop, hub, &sec);
        if (!trans || trans->start(trans) != 0) _exit(4);
        uv_timer_t timer;
        uv_timer_init(&loop, &timer);
        uv_timer_start(&timer, stop_loop_cb, 2000, 0);
        uv_run(&loop, UV_RUN_DEFAULT);
        _exit(0);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    size_t len = strlen(request);
    char *line = malloc(len + 2);
    assert(line != NULL);
    memcpy(line, request, len);
    line[len] = '\n';
    line[len + 1] = '\0';
    assert(write(in_pipe[1], line, len + 1) == (ssize_t)(len + 1));
    free(line);
    close(in_pipe[1]);
    char *out = malloc(8192);
    assert(out != NULL);
    size_t got = 0;
    ssize_t n;
    while (got + 1 < 8192 && (n = read(out_pipe[0], out + got, 8192 - got - 1)) > 0) {
        got += (size_t)n;
    }
    out[got] = '\0';
    close(out_pipe[0]);
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status));
    assert(WEXITSTATUS(status) == 0);
    return out;
}

static void test_stdio_security_gate(void) {
    printf("[TEST] Testing stdio transport security gate...\n");
    const char *req =
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{"
        "\"name\":\"datahub_write_tag\",\"arguments\":{\"tag_id\":1,\"value\":2.0}}}";

    /* Minimum/default context cannot invoke an L1 write tool. */
    char *denied = run_stdio_request(req, MCP_SEC_L0_SAFE_READ);
    assert(strstr(denied, "-32002") != NULL);
    assert(strstr(denied, "Privilege Insufficient") != NULL);
    free(denied);

    /* Explicitly authorized L1 context reaches the dispatcher. */
    char *allowed = run_stdio_request(req, MCP_SEC_L1_PARAM_TUNING);
    assert(strstr(allowed, "Privilege Insufficient") == NULL);
    assert(strstr(allowed, "written_value") != NULL);
    free(allowed);
    printf("  --> stdio transport security gate verified successfully!\n");
}

int main(void) {
    printf("=== EdgeOS Industrial MCP Server Protocol Tests (AEP-506) ===\n");
    test_stdio_transport_lifecycle();
    test_stdio_security_gate();
    printf("=== All MCP Server Protocol Tests PASSED ===\n");
    return 0;
}
