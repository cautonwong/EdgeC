#include <cjson/cJSON.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "edge_app_sdk.hpp"

namespace {
bool write_all(int fd, const void* data, size_t len) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    while (len > 0) {
        ssize_t n = ::write(fd, p, len);
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

bool read_all(int fd, void* data, size_t len) {
    unsigned char* p = static_cast<unsigned char*>(data);
    while (len > 0) {
        ssize_t n = ::read(fd, p, len);
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

bool send_frame(int fd, const std::string& body) {
    uint32_t len = static_cast<uint32_t>(body.size());
    unsigned char h[4] = {static_cast<unsigned char>(len >> 24),
                          static_cast<unsigned char>(len >> 16),
                          static_cast<unsigned char>(len >> 8),
                          static_cast<unsigned char>(len)};
    return write_all(fd, h, 4) && write_all(fd, body.data(), body.size());
}

bool recv_frame(int fd, std::string& out) {
    unsigned char h[4];
    if (!read_all(fd, h, 4)) return false;
    uint32_t len = (static_cast<uint32_t>(h[0]) << 24) | (static_cast<uint32_t>(h[1]) << 16) |
                   (static_cast<uint32_t>(h[2]) << 8) | static_cast<uint32_t>(h[3]);
    out.resize(len);
    return len == 0 || read_all(fd, out.data(), len);
}

std::string load_file(const std::string& rel) {
    for (const char* prefix : {"", "../", "../../"}) {
        std::ifstream in(std::string(prefix) + rel, std::ios::binary);
        if (!in) continue;
        std::ostringstream buffer;
        buffer << in.rdbuf();
        return buffer.str();
    }
    return "";
}

struct HostState {
    int fd = -1;
    const cJSON* steps = nullptr;
    std::string failure;
};

void host_thread(HostState* host) {
    std::string frame;
    int index = 0;
    const cJSON* step = nullptr;
    cJSON_ArrayForEach(step, host->steps) {
        if (!recv_frame(host->fd, frame)) {
            host->failure = "host timed out waiting for step " + std::to_string(index);
            return;
        }
        cJSON* request = cJSON_Parse(frame.c_str());
        if (request == nullptr) {
            host->failure = "request is not JSON";
            return;
        }
        const cJSON* want_fn = cJSON_GetObjectItem(step, "fn");
        const cJSON* got_fn = cJSON_GetObjectItem(request, "fn");
        if (!cJSON_IsString(got_fn) || std::strcmp(got_fn->valuestring, want_fn->valuestring) != 0) {
            host->failure = "step " + std::to_string(index) + " fn mismatch";
            cJSON_Delete(request);
            return;
        }
        const cJSON* want_args = cJSON_GetObjectItem(step, "args");
        const cJSON* got_args = cJSON_GetObjectItem(request, "args");
        if (!cJSON_Compare(got_args, want_args, 1)) {
            char* want = cJSON_PrintUnformatted(want_args);
            char* got = cJSON_PrintUnformatted(got_args);
            host->failure = "step " + std::to_string(index) + " args mismatch got=" +
                            (got ? got : "null") + " want=" + (want ? want : "null");
            free(want);
            free(got);
            cJSON_Delete(request);
            return;
        }
        const cJSON* expect = cJSON_GetObjectItem(step, "expect");
        cJSON* response = cJSON_CreateObject();
        cJSON_AddNumberToObject(response, "id", cJSON_GetObjectItem(request, "id")->valuedouble);
        if (cJSON_IsTrue(cJSON_GetObjectItem(expect, "ok"))) {
            cJSON_AddTrueToObject(response, "ok");
            cJSON_AddItemToObject(response, "result",
                                  cJSON_Duplicate(cJSON_GetObjectItem(expect, "result"), 1));
        } else {
            cJSON_AddFalseToObject(response, "ok");
            cJSON_AddStringToObject(response, "code",
                                    cJSON_GetObjectItem(expect, "code")->valuestring);
        }
        char* body = cJSON_PrintUnformatted(response);
        bool sent = body != nullptr && send_frame(host->fd, body);
        free(body);
        cJSON_Delete(response);
        cJSON_Delete(request);
        if (!sent) {
            host->failure = "response write failed";
            return;
        }
        index++;
    }
}
}  // namespace

int main() {
    std::string text = load_file("sdk/conformance/vectors_v2.json");
    if (text.empty()) {
        std::cerr << "cannot find sdk/conformance/vectors_v2.json\n";
        return 1;
    }
    cJSON* root = cJSON_Parse(text.c_str());
    if (root == nullptr) {
        std::cerr << "vectors_v2.json is not valid JSON\n";
        return 1;
    }
    int passed = 0;
    int total = 0;
    const cJSON* vector = nullptr;
    cJSON_ArrayForEach(vector, cJSON_GetObjectItem(root, "vectors")) {
        total++;
        const char* name = cJSON_GetObjectItem(vector, "name")->valuestring;
        int sockets[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) {
            std::cerr << "FAIL v2 " << name << ": socketpair\n";
            continue;
        }
        int rc = 0;
        struct timeval timeout = {2, 0};
        setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        setsockopt(sockets[1], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        HostState host;
        host.fd = sockets[1];
        host.steps = cJSON_GetObjectItem(vector, "steps");
        std::thread thread(host_thread, &host);
        edgeappsdk::Client client(sockets[0]);
        const cJSON* step = nullptr;
        int index = 0;
        bool ok = true;
        cJSON_ArrayForEach(step, host.steps) {
            const char* fn = cJSON_GetObjectItem(step, "fn")->valuestring;
            char* args = cJSON_PrintUnformatted(cJSON_GetObjectItem(step, "args"));
            std::string result;
            std::string err = client.call(fn, args ? args : "{}", result);
            free(args);
            const cJSON* expect = cJSON_GetObjectItem(step, "expect");
            if (cJSON_IsTrue(cJSON_GetObjectItem(expect, "ok"))) {
                cJSON* got = cJSON_Parse(result.c_str());
                if (!err.empty() || got == nullptr ||
                    !cJSON_Compare(got, cJSON_GetObjectItem(expect, "result"), 1)) {
                    std::cerr << "FAIL v2 " << name << " step " << index << " " << fn
                              << " result mismatch err=" << err << " result=" << result << "\n";
                    ok = false;
                }
                cJSON_Delete(got);
            } else {
                const char* code = cJSON_GetObjectItem(expect, "code")->valuestring;
                if (err != code) {
                    std::cerr << "FAIL v2 " << name << " step " << index << " " << fn
                              << " error got " << err << " want " << code << "\n";
                    ok = false;
                }
            }
            index++;
        }
        ::close(sockets[0]);
        thread.join();
        ::close(sockets[1]);
        if (!host.failure.empty()) {
            std::cerr << "FAIL v2 " << name << " host: " << host.failure << "\n";
            ok = false;
        }
        if (ok) {
            passed++;
            std::cout << "PASS v2 " << name << "\n";
        }
        rc = ok ? 0 : 1;
        (void)rc;
    }
    cJSON_Delete(root);
    std::cout << "sdk v2 conformance (cpp): " << passed << "/" << total << " vectors passed\n";
    return passed == total ? 0 : 1;
}
