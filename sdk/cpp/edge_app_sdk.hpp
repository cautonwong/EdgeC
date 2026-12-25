// Thin header-only C++ client for edgeos:app@2.0.0 (additive over v1 framing).
#ifndef EDGE_APP_SDK_HPP
#define EDGE_APP_SDK_HPP

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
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

inline bool is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

inline int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7f) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7ff) {
        out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp <= 0xffff) {
        out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp <= 0x10ffff) {
        out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
        append_utf8(out, 0xfffd);
    }
}

inline std::string unquote(const std::string& raw) {
    if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') return "";
    const size_t end = raw.size() - 1;
    std::string out;
    for (size_t i = 1; i < end; i++) {
        char c = raw[i];
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (i + 1 >= end) break;
        char esc = raw[++i];
        switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                if (i + 4 >= end) return out;
                uint32_t cp = 0;
                bool ok = true;
                for (int k = 0; k < 4; k++) {
                    int h = hex_digit(raw[i + 1 + static_cast<size_t>(k)]);
                    if (h < 0) {
                        ok = false;
                        break;
                    }
                    cp = (cp << 4) | static_cast<uint32_t>(h);
                }
                if (!ok) {
                    out.push_back('u');
                    break;
                }
                i += 4;
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    uint32_t low = 0;
                    bool low_ok = false;
                    if (i + 6 < end && raw[i + 1] == '\\' && raw[i + 2] == 'u') {
                        low_ok = true;
                        for (int k = 0; k < 4; k++) {
                            int h = hex_digit(raw[i + 3 + static_cast<size_t>(k)]);
                            if (h < 0) {
                                low_ok = false;
                                break;
                            }
                            low = (low << 4) | static_cast<uint32_t>(h);
                        }
                    }
                    if (low_ok && low >= 0xdc00 && low <= 0xdfff) {
                        cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                        i += 6;
                    } else {
                        cp = 0xfffd;
                    }
                } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                    cp = 0xfffd;
                }
                append_utf8(out, cp);
                break;
            }
            default: out.push_back(esc); break;
        }
    }
    return out;
}

inline std::string quote(const std::string& value) {
    static const char* hex = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out.push_back(hex[c >> 4]);
                    out.push_back(hex[c & 0x0f]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

inline std::string trim_ws(const std::string& value) {
    size_t begin = 0;
    size_t end = value.size();
    while (begin < end && is_ws(value[begin])) ++begin;
    while (end > begin && is_ws(value[end - 1])) --end;
    return value.substr(begin, end - begin);
}

inline constexpr size_t kMaxFrameBytes = 1u << 20;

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
        out.emplace_back(key, trim_ws(json.substr(val_start, i - val_start)));
    }
}
}  // namespace detail

class Client {
public:
    using EventHandler = std::function<void(const std::string& args_json)>;

    explicit Client(int fd) : fd_(fd) {}
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    /** Install the app_on_event consumer; events are dispatched and ACKed during call(). */
    void set_event_handler(EventHandler handler) { event_handler_ = std::move(handler); }

    // Returns "" on success with result_json populated; otherwise returns the
    // host error code ("denied_scope", "protocol", "transport", ...).
    std::string call(const std::string& fn, const std::string& args_json, std::string& result_json) {
        const uint64_t id = next_id_++;
        std::string body = "{\"id\":" + std::to_string(id) + ",\"fn\":" + detail::quote(fn) +
                           ",\"args\":" + args_json + "}";
        if (body.size() > detail::kMaxFrameBytes) return "protocol";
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
            if (is_event) {
                std::string event_id = "0";
                std::string event_args = "{}";
                for (const auto& field : fields) {
                    if (field.first == "id") event_id = field.second;
                    else if (field.first == "args") event_args = field.second;
                }
                if (event_queue_.size() == 16) event_queue_.erase(event_queue_.begin());
                event_queue_.push_back({event_id, event_args});
                continue;
            }
            std::string ok_raw, result_raw, code_raw, id_raw;
            for (const auto& field : fields) {
                if (field.first == "ok") ok_raw = field.second;
                else if (field.first == "result") result_raw = field.second;
                else if (field.first == "code") code_raw = field.second;
                else if (field.first == "id") id_raw = field.second;
            }
            if (id_raw != std::to_string(id) || ok_raw.empty()) return "protocol";
            std::vector<QueuedEvent> events;
            events.swap(event_queue_);
            for (const auto& event : events) {
                auto handler = event_handler_;
                if (handler) handler(event.args);
                std::string ack = "{\"id\":" + event.id + "}";
                uint32_t ack_len = static_cast<uint32_t>(ack.size());
                unsigned char ack_header[4] = {static_cast<unsigned char>(ack_len >> 24),
                                               static_cast<unsigned char>(ack_len >> 16),
                                               static_cast<unsigned char>(ack_len >> 8),
                                               static_cast<unsigned char>(ack_len)};
                if (!detail::send_all(fd_, ack_header, 4) ||
                    !detail::send_all(fd_, ack.data(), ack.size())) {
                    return "transport";
                }
            }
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
    struct QueuedEvent {
        std::string id;
        std::string args;
    };

    int fd_;
    uint64_t next_id_ = 1;
    EventHandler event_handler_;
    std::vector<QueuedEvent> event_queue_;
};

}  // namespace edgeappsdk

#endif
