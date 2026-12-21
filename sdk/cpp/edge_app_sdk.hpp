// Thin header-only C++ client for edgeos:app@2.0.0 (additive over v1 framing).
#ifndef EDGE_APP_SDK_HPP
#define EDGE_APP_SDK_HPP

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

#include "edge_app_abi_v2.hpp"

namespace edgeappsdk {

namespace detail {
inline bool send_all(int fd, const void* data, size_t len) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    while (len > 0) {
        ssize_t n = ::write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

inline bool read_all(int fd, void* data, size_t len) {
    unsigned char* p = static_cast<unsigned char*>(data);
    while (len > 0) {
        ssize_t n = ::read(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

inline std::string unquote(const std::string& raw) {
    if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') return "";
    std::string out;
    for (size_t i = 1; i + 1 < raw.size(); i++) {
        if (raw[i] == '\\' && i + 2 < raw.size()) {
            ++i;
            switch (raw[i]) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(raw[i]); break;
            }
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}

// Split a JSON object into top-level key -> raw value slices.
inline void top_level_fields(const std::string& json, std::vector<std::pair<std::string, std::string>>& out) {
    size_t i = 0;
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\n' || json[i] == '\r')) ++i;
    if (i >= json.size() || json[i] != '{') return;
    ++i;
    while (i < json.size()) {
        while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\n' || json[i] == '\r' || json[i] == ',')) ++i;
        if (i >= json.size() || json[i] == '}') break;
        if (json[i] != '"') return;
        size_t key_start = i;
        ++i;
        while (i < json.size()) {
            if (json[i] == '\\') { i += 2; continue; }
            if (json[i] == '"') { ++i; break; }
            ++i;
        }
        std::string key = unquote(json.substr(key_start, i - key_start));
        while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\n' || json[i] == '\r')) ++i;
        if (i >= json.size() || json[i] != ':') return;
        ++i;
        while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\n' || json[i] == '\r')) ++i;
        size_t val_start = i;
        int depth = 0;
        bool in_string = false;
        while (i < json.size()) {
            char c = json[i];
            if (in_string) {
                if (c == '\\') { i += 2; continue; }
                if (c == '"') in_string = false;
                ++i;
                continue;
            }
            if (c == '"') { in_string = true; ++i; continue; }
            if (c == '{' || c == '[') { depth++; ++i; continue; }
            if (c == '}' || c == ']') {
                if (depth == 0) break;
                depth--; ++i; continue;
            }
            if (c == ',' && depth == 0) break;
            ++i;
        }
        out.emplace_back(key, json.substr(val_start, i - val_start));
    }
}
}  // namespace detail

class Client {
public:
    explicit Client(int fd) : fd_(fd) {}
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // Returns "" on success with result_json populated; otherwise returns the
    // host error code ("denied_scope", "protocol", "transport", ...).
    std::string call(const std::string& fn, const std::string& args_json, std::string& result_json) {
        const uint64_t id = next_id_++;
        std::string body = "{\"id\":" + std::to_string(id) + ",\"fn\":\"" + fn + "\",\"args\":" +
                           args_json + "}";
        uint32_t prefix = static_cast<uint32_t>(body.size());
        unsigned char header[4] = {static_cast<unsigned char>(prefix >> 24),
                                   static_cast<unsigned char>(prefix >> 16),
                                   static_cast<unsigned char>(prefix >> 8),
                                   static_cast<unsigned char>(prefix)};
        if (!detail::send_all(fd_, header, 4) || !detail::send_all(fd_, body.data(), body.size())) {
            return "transport";
        }
        for (;;) {
            unsigned char in_header[4];
            if (!detail::read_all(fd_, in_header, 4)) return "transport";
            uint32_t len = (static_cast<uint32_t>(in_header[0]) << 24) |
                           (static_cast<uint32_t>(in_header[1]) << 16) |
                           (static_cast<uint32_t>(in_header[2]) << 8) |
                           static_cast<uint32_t>(in_header[3]);
            if (len > (1u << 20)) return "protocol";
            std::string frame(len, '\0');
            if (len > 0 && !detail::read_all(fd_, frame.data(), len)) return "transport";
            std::vector<std::pair<std::string, std::string>> fields;
            detail::top_level_fields(frame, fields);
            std::string fn_value;
            bool is_event = false;
            for (const auto& field : fields) {
                if (field.first == "fn") {
                    fn_value = detail::unquote(field.second);
                    if (fn_value == "app_on_event") is_event = true;
                    break;
                }
            }
            if (is_event) continue;
            std::string ok_raw, result_raw, code_raw, id_raw;
            for (const auto& field : fields) {
                if (field.first == "ok") ok_raw = field.second;
                else if (field.first == "result") result_raw = field.second;
                else if (field.first == "code") code_raw = field.second;
                else if (field.first == "id") id_raw = field.second;
            }
            if (id_raw != std::to_string(id) || ok_raw.empty()) return "protocol";
            if (ok_raw == "true") {
                result_json = result_raw.empty() ? "{}" : result_raw;
                return "";
            }
            if (ok_raw != "false") return "protocol";
            std::string code = detail::unquote(code_raw);
            return code.empty() ? "protocol" : code;
        }
    }

private:
    int fd_;
    uint64_t next_id_ = 1;
};

}  // namespace edgeappsdk

#endif
