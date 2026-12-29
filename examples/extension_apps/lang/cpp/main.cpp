// lang-cpp: minimal C++ .eapp sample (ABI v2 native).
// One-shot smoke app: hello -> resolve -> read -> publish(read+1.0) -> log.
// CI runs it against the fake host in catalog/eapp_harness.py.
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#include "edge_app_sdk.hpp"

namespace {
int fail(const char* what, const std::string& err) {
    std::cerr << "lang-cpp: " << what << " failed: " << err << "\n";
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    int fd = 3;
    for (int i = 1; i + 1 < argc; i++) {
        if (std::strcmp(argv[i], "--fd") == 0) fd = std::atoi(argv[i + 1]);
    }
    edgeappsdk::Client client(fd);
    if (client.poll_step(5000) <= 0) return fail("hello", "no frame");

    std::string result;
    std::string err = client.call(
        "point_resolve", "{\"name\":\"app.lang-cpp.value\"}", result);
    if (!err.empty()) return fail("point_resolve", err);
    if (result.find("\"handle\":7") == std::string::npos) {
        return fail("point_resolve handle", result);
    }
    err = client.call("point_read", "{\"handle\":7}", result);
    if (!err.empty()) return fail("point_read", err);
    if (result.find("220.5") == std::string::npos) {
        return fail("point_read value", result);
    }
    err = client.call(
        "point_publish",
        "{\"handle\":7,\"sample\":{\"value\":{\"float\":221.5},"
        "\"quality\":\"good\",\"source_ts\":0}}",
        result);
    if (!err.empty()) return fail("point_publish", err);
    err = client.call(
        "log",
        "{\"level\":\"info\",\"message\":\"lang-cpp published 221.5\"}",
        result);
    if (!err.empty()) return fail("log", err);
    return 0;
}
