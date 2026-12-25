#include <cjson/cJSON.h>
#include <fcntl.h>
#include <poll.h>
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
#ifdef EDGEC_SOURCE_DIR
    {
        std::ifstream in(std::string(EDGEC_SOURCE_DIR) + "/" + rel, std::ios::binary);
        if (in) {
            std::ostringstream buffer;
            buffer << in.rdbuf();
            return buffer.str();
        }
    }
#endif
    if (const char* root = std::getenv("EDGEC_SOURCE_DIR")) {
        std::ifstream in(std::string(root) + "/" + rel, std::ios::binary);
        if (in) {
            std::ostringstream buffer;
            buffer << in.rdbuf();
            return buffer.str();
        }
    }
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

bool check_spaced_json_and_escapes() {
    const std::string expected_unicode =
        std::string("x\b\f") + "A" + "\xc3\xa9" + "\xe4\xb8\xad" + "\xf0\x9f\x98\x80";
    const std::string raw = "\"x\\b\\f\\u0041\\u00e9\\u4e2d\\uD83D\\uDE00\"";
    if (edgeappsdk::detail::unquote(raw) != expected_unicode) {
        std::cerr << "FAIL cpp unquote escapes\n";
        return false;
    }
    if (edgeappsdk::detail::quote("a\"b\\c\n") != "\"a\\\"b\\\\c\\n\"") {
        std::cerr << "FAIL cpp quote escapes\n";
        return false;
    }
    std::vector<std::pair<std::string, std::string>> fields;
    edgeappsdk::detail::top_level_fields(
        "{\n \"id\" : 42 ,\n \"ok\" : true ,\n \"fn\" : \"now\" ,\n \"result\" : { \"x\" : 1 }\n}",
        fields);
    if (fields.size() != 4 || fields[0].second != "42" || fields[1].second != "true" ||
        fields[2].second != "\"now\"" || fields[3].second != "{ \"x\" : 1 }") {
        std::cerr << "FAIL cpp top_level_fields whitespace trim\n";
        return false;
    }

    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) return false;
    struct timeval timeout = {2, 0};
    setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    std::thread spaced_host([&]() {
        std::string request;
        if (!recv_frame(sockets[1], request)) return;
        send_frame(sockets[1],
                   "{\n \"id\" : 1 ,\n \"fn\" : \"app_on_event\" ,\n \"args\" : {\"kind\":\"tick\"}\n}");
        send_frame(sockets[1],
                   "{\n \"id\" : 1 ,\n \"ok\" : true ,\n \"result\" : {\"now_ms\" : 123}\n}");
    });
    edgeappsdk::Client client(sockets[0]);
    std::string result;
    std::string err = client.call("now", "{}", result);
    ::close(sockets[0]);
    spaced_host.join();
    ::close(sockets[1]);
    cJSON* got = cJSON_Parse(result.c_str());
    bool ok = err.empty() && got != nullptr &&
              cJSON_GetObjectItem(got, "now_ms") != nullptr &&
              cJSON_GetObjectItem(got, "now_ms")->valuedouble == 123;
    cJSON_Delete(got);
    if (!ok) {
        std::cerr << "FAIL cpp spaced JSON response err=" << err << " result=" << result << "\n";
        return false;
    }

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) return false;
    setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    const std::string ugly_fn = "weird\"fn\\\n";
    bool host_ok = false;
    std::thread escape_host([&]() {
        std::string request;
        if (!recv_frame(sockets[1], request)) return;
        cJSON* parsed = cJSON_Parse(request.c_str());
        const cJSON* fn = parsed ? cJSON_GetObjectItem(parsed, "fn") : nullptr;
        host_ok = cJSON_IsString(fn) && ugly_fn == fn->valuestring;
        cJSON_Delete(parsed);
        send_frame(sockets[1], "{\"id\":1,\"ok\":true,\"result\":{}}");
    });
    edgeappsdk::Client escape_client(sockets[0]);
    result.clear();
    err = escape_client.call(ugly_fn, "{}", result);
    ::close(sockets[0]);
    escape_host.join();
    ::close(sockets[1]);
    if (!host_ok || !err.empty()) {
        std::cerr << "FAIL cpp outbound fn escape host_ok=" << host_ok << " err=" << err << "\n";
        return false;
    }
    return true;
}

bool check_oversize_outbound_frame() {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) return false;
    struct timeval timeout = {1, 0};
    setsockopt(sockets[0], SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    edgeappsdk::Client client(sockets[0]);
    std::string big_args = "{\"blob\":\"" + std::string(1u << 20, 'a') + "\"}";
    std::string result;
    std::string err = client.call("now", big_args, result);
    ::close(sockets[0]);
    ::close(sockets[1]);
    if (err != "protocol") {
        std::cerr << "FAIL cpp oversize outbound frame err=" << err << "\n";
        return false;
    }
    return true;
}

bool check_interleaved_event_queue() {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) return false;
    struct timeval timeout = {2, 0};
    setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(sockets[1], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    bool host_ok = false;
    std::thread host([&]() {
        std::string request;
        if (!recv_frame(sockets[1], request)) return;
        cJSON* parsed = cJSON_Parse(request.c_str());
        const cJSON* fn = parsed ? cJSON_GetObjectItem(parsed, "fn") : nullptr;
        if (!cJSON_IsString(fn) || std::strcmp(fn->valuestring, "point_read") != 0) {
            cJSON_Delete(parsed);
            return;
        }
        std::string id_raw = "1";
        const cJSON* id_item = cJSON_GetObjectItem(parsed, "id");
        if (id_item) id_raw = std::to_string((long long)id_item->valuedouble);
        cJSON_Delete(parsed);
        send_frame(sockets[1],
                   "{\"id\":201,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"point_change\","
                   "\"payload\":\"a\"}}");
        send_frame(sockets[1],
                   "{\"id\":202,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"tick\","
                   "\"payload\":\"b\"}}");
        send_frame(sockets[1], "{\"id\":" + id_raw +
                                   ",\"ok\":true,\"result\":{\"value\":{\"float\":2.5},"
                                   "\"quality\":\"good\",\"source_ts\":9}}");
        for (const char* want : {"201", "202"}) {
            std::string ack;
            if (!recv_frame(sockets[1], ack)) return;
            cJSON* acked = cJSON_Parse(ack.c_str());
            const cJSON* ack_id = acked ? cJSON_GetObjectItem(acked, "id") : nullptr;
            if (!cJSON_IsNumber(ack_id) || (long long)ack_id->valuedouble != std::atoll(want)) {
                cJSON_Delete(acked);
                return;
            }
            cJSON_Delete(acked);
        }
        std::string second;
        if (!recv_frame(sockets[1], second)) return;
        cJSON* second_json = cJSON_Parse(second.c_str());
        const cJSON* second_fn = second_json ? cJSON_GetObjectItem(second_json, "fn") : nullptr;
        const cJSON* second_id = second_json ? cJSON_GetObjectItem(second_json, "id") : nullptr;
        if (!cJSON_IsString(second_fn) || std::strcmp(second_fn->valuestring, "now") != 0 ||
            !second_id) {
            cJSON_Delete(second_json);
            return;
        }
        send_frame(sockets[1],
                   "{\"id\":" + std::to_string((long long)second_id->valuedouble) +
                       ",\"ok\":true,\"result\":{\"now_ms\":123}}");
        cJSON_Delete(second_json);
        host_ok = true;
    });
    edgeappsdk::Client client(sockets[0]);
    std::vector<std::string> events;
    client.set_event_handler([&](const std::string& args) { events.push_back(args); });
    std::string result;
    std::string err = client.call("point_read", "{\"handle\":7}", result);
    std::string now_result;
    std::string now_err = client.call("now", "{}", now_result);
    ::close(sockets[0]);
    host.join();
    ::close(sockets[1]);
    cJSON* got = cJSON_Parse(result.c_str());
    bool ok = err.empty() && now_err.empty() && got != nullptr &&
              cJSON_GetObjectItem(got, "quality") != nullptr &&
              std::string(cJSON_GetObjectItem(got, "quality")->valuestring) == "good" &&
              now_result.find("\"now_ms\":123") != std::string::npos && host_ok &&
              events.size() == 2 && events[0].find("point_change") != std::string::npos &&
              events[1].find("tick") != std::string::npos;
    cJSON_Delete(got);
    if (!ok) {
        std::cerr << "FAIL cpp interleaved events err=" << err << " now_err=" << now_err
                  << " host_ok=" << host_ok << " events=" << events.size() << "\n";
    }
    return ok;
}

bool check_reentrant_event_handler() {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) return false;
    struct timeval timeout = {2, 0};
    setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(sockets[1], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    bool host_ok = false;
    std::thread host([&]() {
        std::string request;
        if (!recv_frame(sockets[1], request)) return;
        cJSON* parsed = cJSON_Parse(request.c_str());
        const cJSON* fn = parsed ? cJSON_GetObjectItem(parsed, "fn") : nullptr;
        const cJSON* outer_id = parsed ? cJSON_GetObjectItem(parsed, "id") : nullptr;
        if (!cJSON_IsString(fn) || std::strcmp(fn->valuestring, "point_read") != 0 ||
            !outer_id) {
            cJSON_Delete(parsed);
            return;
        }
        std::string outer_id_raw = std::to_string((long long)outer_id->valuedouble);
        cJSON_Delete(parsed);
        send_frame(sockets[1],
                   "{\"id\":301,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"outer\"}}");
        send_frame(sockets[1], "{\"id\":" + outer_id_raw +
                                   ",\"ok\":true,\"result\":{\"value\":{\"float\":2.5},"
                                   "\"quality\":\"good\",\"source_ts\":9}}");
        std::string nested;
        if (!recv_frame(sockets[1], nested)) return;
        cJSON* nested_json = cJSON_Parse(nested.c_str());
        const cJSON* nested_fn = nested_json ? cJSON_GetObjectItem(nested_json, "fn") : nullptr;
        const cJSON* nested_id = nested_json ? cJSON_GetObjectItem(nested_json, "id") : nullptr;
        if (!cJSON_IsString(nested_fn) || std::strcmp(nested_fn->valuestring, "now") != 0 ||
            !nested_id) {
            cJSON_Delete(nested_json);
            return;
        }
        send_frame(sockets[1],
                   "{\"id\":" + std::to_string((long long)nested_id->valuedouble) +
                       ",\"ok\":true,\"result\":{\"now_ms\":456}}");
        cJSON_Delete(nested_json);
        std::string ack;
        if (!recv_frame(sockets[1], ack)) return;
        cJSON* acked = cJSON_Parse(ack.c_str());
        const cJSON* ack_id = acked ? cJSON_GetObjectItem(acked, "id") : nullptr;
        if (!cJSON_IsNumber(ack_id) || (long long)ack_id->valuedouble != 301) {
            cJSON_Delete(acked);
            return;
        }
        cJSON_Delete(acked);
        host_ok = true;
    });
    edgeappsdk::Client client(sockets[0]);
    int nested_calls = 0;
    std::string nested_result;
    std::string nested_err;
    client.set_event_handler([&](const std::string& args) {
        if (args.find("outer") == std::string::npos) return;
        nested_calls++;
        nested_err = client.call("now", "{}", nested_result);
    });
    std::string result;
    std::string err = client.call("point_read", "{\"handle\":7}", result);
    ::close(sockets[0]);
    host.join();
    ::close(sockets[1]);
    cJSON* got = cJSON_Parse(result.c_str());
    bool ok = err.empty() && host_ok && nested_calls == 1 && nested_err.empty() &&
              nested_result.find("\"now_ms\":456") != std::string::npos && got != nullptr &&
              cJSON_GetObjectItem(got, "quality") != nullptr &&
              std::string(cJSON_GetObjectItem(got, "quality")->valuestring) == "good";
    cJSON_Delete(got);
    if (!ok) {
        std::cerr << "FAIL cpp reentrant event err=" << err << " nested_err=" << nested_err
                  << " nested_calls=" << nested_calls << " host_ok=" << host_ok << "\n";
    }
    return ok;
}

bool check_fd_poll_step_and_call() {
    auto wire = [](const std::string& body) {
        uint32_t len = static_cast<uint32_t>(body.size());
        std::string out(4, '\0');
        out[0] = static_cast<char>(len >> 24);
        out[1] = static_cast<char>(len >> 16);
        out[2] = static_cast<char>(len >> 8);
        out[3] = static_cast<char>(len);
        out += body;
        return out;
    };
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) return false;
    struct timeval timeout = {2, 0};
    setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(sockets[1], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    edgeappsdk::Client client(sockets[0]);
    if (client.fd() != sockets[0]) {
        std::cerr << "FAIL cpp fd() mismatch\n";
        return false;
    }
    int flags = fcntl(client.fd(), F_GETFL, 0);
    if (flags < 0 || fcntl(client.fd(), F_SETFL, flags | O_NONBLOCK) != 0) {
        std::cerr << "FAIL cpp set O_NONBLOCK\n";
        return false;
    }
    std::vector<std::string> events;
    client.set_event_handler([&](const std::string& args) { events.push_back(args); });
    if (client.poll_step(0) != 0) {
        std::cerr << "FAIL cpp empty poll_step\n";
        return false;
    }
    if (!send_frame(sockets[1], "{\"id\":0,\"fn\":\"hello\",\"args\":{}}") ||
        client.poll_step(0) <= 0) {
        std::cerr << "FAIL cpp hello poll_step\n";
        return false;
    }
    std::string hello_reply;
    if (!recv_frame(sockets[1], hello_reply) ||
        hello_reply.find("\"abi\":\"1.0.0\"") == std::string::npos) {
        std::cerr << "FAIL cpp hello reply " << hello_reply << "\n";
        return false;
    }

    const std::string event_a =
        "{\"id\":301,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"point_change\","
        "\"payload\":\"partial\"}}";
    const std::string wire_a = wire(event_a);
    if (!write_all(sockets[1], wire_a.data(), 1) || client.poll_step(0) != 0) {
        std::cerr << "FAIL cpp partial header poll_step\n";
        return false;
    }
    if (!write_all(sockets[1], wire_a.data() + 1, wire_a.size() - 1)) return false;
    if (client.poll_step(0) <= 0) {
        std::cerr << "FAIL cpp partial frame dispatch\n";
        return false;
    }
    std::string ack;
    if (!recv_frame(sockets[1], ack) || ack.find("\"id\":301") == std::string::npos ||
        events.size() != 1 || events[0].find("partial") == std::string::npos) {
        std::cerr << "FAIL cpp event ack=" << ack << " events=" << events.size() << "\n";
        return false;
    }

    int pfd[2];
    if (pipe(pfd) != 0) return false;
    if (!send_frame(sockets[1],
                    "{\"id\":302,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"pipe\"}}") ||
        write_all(pfd[1], "x", 1) != true) {
        return false;
    }
    struct pollfd fds[2] = {{.fd = client.fd(), .events = POLLIN, .revents = 0},
                            {.fd = pfd[0], .events = POLLIN, .revents = 0}};
    if (::poll(fds, 2, 1000) != 2 || !(fds[0].revents & POLLIN) ||
        !(fds[1].revents & POLLIN)) {
        std::cerr << "FAIL cpp multifd poll\n";
        return false;
    }
    char pipe_byte = 0;
    if (!read_all(pfd[0], &pipe_byte, 1) || pipe_byte != 'x' ||
        client.poll_step(0) <= 0 || !recv_frame(sockets[1], ack) ||
        ack.find("\"id\":302") == std::string::npos || events.size() != 2) {
        std::cerr << "FAIL cpp multifd dispatch ack=" << ack << "\n";
        return false;
    }
    ::close(pfd[0]);
    ::close(pfd[1]);

    bool host_ok = false;
    std::thread host([&]() {
        std::string request;
        if (!recv_frame(sockets[1], request)) return;
        if (request.find("\"fn\":\"now\"") == std::string::npos ||
            request.find("\"id\":1") == std::string::npos) {
            return;
        }
        host_ok = send_frame(sockets[1],
                             "{\"id\":1,\"ok\":true,\"result\":{\"now_ms\":321}}");
    });
    std::string result;
    std::string err = client.call("now", "{}", result);
    host.join();
    ::close(sockets[0]);
    ::close(sockets[1]);
    if (!err.empty() || !host_ok || result.find("\"now_ms\":321") == std::string::npos) {
        std::cerr << "FAIL cpp call after poll_step err=" << err << " result=" << result << "\n";
        return false;
    }
    return true;
}

bool check_blocking_socket_rcvtimeo() {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) return false;
    struct timeval timeout = {0, 100000};
    if (setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) != 0) {
        ::close(sockets[0]);
        ::close(sockets[1]);
        return false;
    }
    edgeappsdk::Client client(sockets[0]);
    std::string result;
    std::string err = client.call("now", "{}", result);
    ::close(sockets[0]);
    ::close(sockets[1]);
    if (err != "transport") {
        std::cerr << "FAIL cpp blocking SO_RCVTIMEO err=" << err << "\n";
        return false;
    }
    return true;
}

}  // namespace

int main() {
    if (!check_spaced_json_and_escapes() || !check_oversize_outbound_frame() ||
        !check_interleaved_event_queue() || !check_reentrant_event_handler() ||
        !check_fd_poll_step_and_call() || !check_blocking_socket_rcvtimeo()) {
        return 1;
    }
    std::cout << "PASS cpp parser and framing regressions\n";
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
