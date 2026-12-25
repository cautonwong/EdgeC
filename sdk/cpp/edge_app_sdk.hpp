// Thin header-only C++ client for edgeos:app@2.0.0 (additive over v1 framing).
#ifndef EDGE_APP_SDK_HPP
#define EDGE_APP_SDK_HPP

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>

#include "edge_app_abi_v2.hpp"

namespace edgeappsdk {

namespace detail {
inline bool would_block(int err) {
    if (err == EAGAIN) return true;
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
    if (err == EWOULDBLOCK) return true;
#endif
    return false;
}

inline bool fd_is_nonblocking(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    return flags >= 0 && (flags & O_NONBLOCK) != 0;
}

inline bool wait_fd(int fd, short events) {
    struct pollfd pfd = {.fd = fd, .events = events, .revents = 0};
    for (;;) {
        pfd.revents = 0;
        int rc = ::poll(&pfd, 1, -1);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (rc == 0) continue;
        if (pfd.revents & (POLLERR | POLLNVAL)) return false;
        if (pfd.revents & (events | POLLHUP)) return true;
    }
}

inline bool send_all(int fd, const void* data, size_t len) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    while (len > 0) {
        ssize_t n = ::write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (would_block(errno)) {
                if (!fd_is_nonblocking(fd)) return false;
                if (!wait_fd(fd, POLLOUT)) return false;
                continue;
            }
            return false;
        }
        if (n == 0) return false;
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
            if (would_block(errno)) {
                if (!fd_is_nonblocking(fd)) return false;
                if (!wait_fd(fd, POLLIN)) return false;
                continue;
            }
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

    /** Install the app_on_event consumer; events are dispatched and ACKed during call()/poll_step(). */
    void set_event_handler(EventHandler handler) { event_handler_ = std::move(handler); }

    int fd() const noexcept { return fd_; }

    // Non-blocking reactor step over the shared incremental receive buffer.
    // Returns >0 host frames dispatched, 0 timeout/incomplete, -1 EOF/protocol error.
    int poll_step(int timeout_ms = 0) {
        if (fd_ < 0) return -1;
        int dispatched = 0;
        const auto start = std::chrono::steady_clock::now();
        for (;;) {
            for (;;) {
                std::string frame;
                bool protocol = false;
                if (!rx_take_frame(frame, protocol)) {
                    if (protocol) return -1;
                    break;
                }
                if (dispatch_host_frame(frame) != 0) return -1;
                dispatched++;
            }
            int wait = 0;
            if (dispatched == 0) {
                if (timeout_ms < 0) {
                    wait = -1;
                } else {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now() - start)
                                             .count();
                    const long rem = static_cast<long>(timeout_ms) - static_cast<long>(elapsed);
                    wait = rem > 0 ? static_cast<int>(rem) : 0;
                }
            }
            struct pollfd pfd = {.fd = fd_, .events = POLLIN, .revents = 0};
            int rc = 0;
            for (;;) {
                rc = ::poll(&pfd, 1, wait);
                if (rc < 0 && errno == EINTR) {
                    if (timeout_ms < 0 || dispatched > 0) continue;
                    const auto elapsed =
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count();
                    const long rem =
                        static_cast<long>(timeout_ms) - static_cast<long>(elapsed);
                    if (rem <= 0) return 0;
                    wait = static_cast<int>(rem > 0 ? rem : 0);
                    continue;
                }
                break;
            }
            if (rc < 0) return -1;
            if (rc == 0) return dispatched > 0 ? dispatched : 0;
            if (pfd.revents & (POLLERR | POLLNVAL)) return -1;
            if (!(pfd.revents & (POLLIN | POLLHUP))) {
                return dispatched > 0 ? dispatched : -1;
            }
            size_t need = 0;
            if (!rx_next_need(need)) return -1;
            if (need == 0) continue;
            const size_t old = rx_buf_.size();
            rx_buf_.resize(old + need);
            const ssize_t n = ::read(fd_, rx_buf_.data() + old, need);
            if (n < 0) {
                rx_buf_.resize(old);
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    if (dispatched > 0) return dispatched;
                    continue;
                }
                return -1;
            }
            if (n == 0) {
                rx_buf_.resize(old);
                return dispatched > 0 ? dispatched : -1;
            }
            rx_buf_.resize(old + static_cast<size_t>(n));
        }
    }

    // Returns "" on success with result_json populated; otherwise returns the
    // host error code ("denied_scope", "protocol", "transport", ...).
    std::string call(const std::string& fn, const std::string& args_json, std::string& result_json) {
        const uint64_t id = next_id_++;
        std::string body = "{\"id\":" + std::to_string(id) + ",\"fn\":" + detail::quote(fn) +
                           ",\"args\":" + args_json + "}";
        if (body.size() > detail::kMaxFrameBytes) return "protocol";
        if (!send_body(body)) return "transport";
        for (;;) {
            std::string frame;
            std::string read_err = read_frame_blocking(frame);
            if (!read_err.empty()) return read_err;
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
                if (!send_body(ack)) return "transport";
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

    static uint32_t header_len(const unsigned char* h) {
        return (static_cast<uint32_t>(h[0]) << 24) | (static_cast<uint32_t>(h[1]) << 16) |
               (static_cast<uint32_t>(h[2]) << 8) | static_cast<uint32_t>(h[3]);
    }

    bool send_body(const std::string& body) {
        if (body.size() > detail::kMaxFrameBytes) return false;
        const uint32_t prefix = static_cast<uint32_t>(body.size());
        unsigned char header[4] = {static_cast<unsigned char>(prefix >> 24),
                                   static_cast<unsigned char>(prefix >> 16),
                                   static_cast<unsigned char>(prefix >> 8),
                                   static_cast<unsigned char>(prefix)};
        return detail::send_all(fd_, header, 4) &&
               detail::send_all(fd_, body.data(), body.size());
    }

    bool rx_take_frame(std::string& out, bool& protocol) {
        protocol = false;
        if (rx_buf_.size() < 4) return false;
        const uint32_t len = header_len(rx_buf_.data());
        if (len == 0 || len > detail::kMaxFrameBytes) {
            rx_buf_.clear();
            protocol = true;
            return false;
        }
        const size_t total = 4u + static_cast<size_t>(len);
        if (rx_buf_.size() < total) return false;
        out.assign(reinterpret_cast<const char*>(rx_buf_.data() + 4),
                   static_cast<size_t>(len));
        rx_buf_.erase(rx_buf_.begin(),
                      rx_buf_.begin() + static_cast<std::ptrdiff_t>(total));
        return true;
    }

    bool rx_next_need(size_t& need) const {
        if (rx_buf_.size() < 4) {
            need = 4u - rx_buf_.size();
            return true;
        }
        const uint32_t len = header_len(rx_buf_.data());
        if (len == 0 || len > detail::kMaxFrameBytes) return false;
        const size_t total = 4u + static_cast<size_t>(len);
        if (rx_buf_.size() >= total) {
            need = 0;
            return true;
        }
        need = total - rx_buf_.size();
        return true;
    }

    std::string read_frame_blocking(std::string& frame) {
        for (;;) {
            bool protocol = false;
            if (rx_take_frame(frame, protocol)) return "";
            if (protocol) return "protocol";
            size_t need = 0;
            if (!rx_next_need(need) || need == 0) return "protocol";
            const size_t old = rx_buf_.size();
            rx_buf_.resize(old + need);
            ssize_t n = 0;
            for (;;) {
                n = ::read(fd_, rx_buf_.data() + old, need);
                if (n < 0 && errno == EINTR) continue;
                if (n < 0 && detail::would_block(errno)) {
                    if (!detail::fd_is_nonblocking(fd_)) {
                        rx_buf_.resize(old);
                        return "transport";
                    }
                    if (!detail::wait_fd(fd_, POLLIN)) {
                        rx_buf_.resize(old);
                        return "transport";
                    }
                    continue;
                }
                break;
            }
            if (n <= 0) {
                rx_buf_.resize(old);
                return "transport";
            }
            rx_buf_.resize(old + static_cast<size_t>(n));
        }
    }

    int dispatch_host_frame(const std::string& frame) {
        std::vector<std::pair<std::string, std::string>> fields;
        detail::top_level_fields(frame, fields);
        std::string id_raw = "0";
        std::string fn;
        std::string args = "{}";
        for (const auto& field : fields) {
            if (field.first == "id") id_raw = field.second;
            else if (field.first == "fn") fn = detail::unquote(field.second);
            else if (field.first == "args") args = field.second;
        }
        if (fn.empty()) return -1;
        if (fn == "app_on_event") {
            auto handler = event_handler_;
            if (handler) handler(args);
            return send_body("{\"id\":" + id_raw + "}") ? 0 : -1;
        }
        if (fn == "hello") {
            return send_body("{\"id\":" + id_raw +
                             ",\"ok\":true,\"result\":{\"abi\":\"1.0.0\"}}")
                       ? 0
                       : -1;
        }
        if (fn == "app_init" || fn == "app_stop") {
            return send_body("{\"id\":" + id_raw + ",\"ok\":true,\"result\":{}}") ? 0 : -1;
        }
        return send_body("{\"id\":" + id_raw + ",\"ok\":false,\"code\":\"not_found\"}") ? 0
                                                                                       : -1;
    }

    int fd_;
    uint64_t next_id_ = 1;
    EventHandler event_handler_;
    std::vector<QueuedEvent> event_queue_;
    std::vector<unsigned char> rx_buf_;
};

}  // namespace edgeappsdk

#endif
