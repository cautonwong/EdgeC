/**
 * @file main.c
 * @brief appctl: local management client for the EdgeC app platform.
 *
 * Speaks HTTP/1.1 over the product's AF_UNIX management socket
 * (EDGE_UDS_SOCK, then EDGEC_APPCTL_SOCK, then /run/edgec/iems.sock).
 * Commands map one-to-one to REST routes and receive the canonical envelope.
 */

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#define CTL_MAX_BODY (8u * 1024u * 1024u)
#define CTL_DEFAULT_SOCK "/run/edgec/iems.sock"
#define CTL_MAX_INPUT (64u * 1024u * 1024u)
#define APPCTL_EXPIRES_SAFE_MAX 9007199254740991ULL /* 2^53 - 1, exact in JSON/double */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} sb_t;

static int sb_reserve(sb_t *sb, size_t extra) {
    size_t need = sb->len + extra + 1;
    if (need <= sb->cap) return 0;
    size_t cap = sb->cap ? sb->cap : 256;
    while (cap < need) cap *= 2;
    char *grown = realloc(sb->data, cap);
    if (!grown) return -1;
    sb->data = grown;
    sb->cap = cap;
    return 0;
}

static void sb_add(sb_t *sb, const char *text, size_t len) {
    if (sb_reserve(sb, len) != 0) return;
    memcpy(sb->data + sb->len, text, len);
    sb->len += len;
    sb->data[sb->len] = '\0';
}

static void sb_adds(sb_t *sb, const char *text) {
    sb_add(sb, text, strlen(text));
}

static void sb_addf(sb_t *sb, const char *fmt, ...) {
    char buffer[128];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    if (n > 0) sb_add(sb, buffer, (size_t)n < sizeof(buffer) ? (size_t)n : sizeof(buffer) - 1);
}

static void sb_add_json_string(sb_t *sb, const char *text) {
    sb_adds(sb, "\"");
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        switch (*p) {
            case '"': sb_adds(sb, "\\\""); break;
            case '\\': sb_adds(sb, "\\\\"); break;
            case '\b': sb_adds(sb, "\\b"); break;
            case '\f': sb_adds(sb, "\\f"); break;
            case '\n': sb_adds(sb, "\\n"); break;
            case '\r': sb_adds(sb, "\\r"); break;
            case '\t': sb_adds(sb, "\\t"); break;
            default:
                if (*p < 0x20) {
                    sb_addf(sb, "\\u%04x", *p);
                } else {
                    sb_add(sb, (const char *)p, 1);
                }
                break;
        }
    }
    sb_adds(sb, "\"");
}

static void sb_add_hex(sb_t *sb, const uint8_t *data, size_t len) {
    static const char digits[] = "0123456789abcdef";
    if (sb_reserve(sb, len * 2) != 0) return;
    for (size_t i = 0; i < len; i++) {
        sb->data[sb->len++] = digits[data[i] >> 4];
        sb->data[sb->len++] = digits[data[i] & 0x0f];
    }
    sb->data[sb->len] = '\0';
}

static int read_file(const char *path, uint8_t **data, size_t *len) {
    *data = NULL;
    *len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "appctl: cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long size = ftell(f);
    if (size < 0 || (unsigned long)size > CTL_MAX_INPUT) {
        fprintf(stderr, "appctl: %s is too large\n", path);
        fclose(f);
        return -1;
    }
    rewind(f);
    uint8_t *buffer = malloc((size_t)size + 1);
    if (!buffer) {
        fclose(f);
        return -1;
    }
    size_t got = fread(buffer, 1, (size_t)size, f);
    fclose(f);
    if (got != (size_t)size) {
        fprintf(stderr, "appctl: short read on %s\n", path);
        free(buffer);
        return -1;
    }
    buffer[size] = '\0';
    *data = buffer;
    *len = (size_t)size;
    return 0;
}

/* Public key files hold 32 raw bytes or 64 hex chars with optional whitespace. */
static int load_public_key(const char *path, uint8_t out[32]) {
    uint8_t *data = NULL;
    size_t len = 0;
    if (read_file(path, &data, &len) != 0) return -1;
    if (len == 32) {
        memcpy(out, data, 32);
        free(data);
        return 0;
    }
    while (len > 0 && (data[len - 1] == '\n' || data[len - 1] == '\r' || data[len - 1] == ' ')) {
        len--;
    }
    if (len != 64) {
        fprintf(stderr, "appctl: %s is not a 32-byte or 64-hex-char key\n", path);
        free(data);
        return -1;
    }
    for (size_t i = 0; i < 32; i++) {
        int hi = data[i * 2] >= '0' && data[i * 2] <= '9'
                     ? data[i * 2] - '0'
                     : (data[i * 2] | 0x20) - 'a' + 10;
        int lo = data[i * 2 + 1] >= '0' && data[i * 2 + 1] <= '9'
                     ? data[i * 2 + 1] - '0'
                     : (data[i * 2 + 1] | 0x20) - 'a' + 10;
        if (hi < 0 || hi > 15 || lo < 0 || lo > 15) {
            fprintf(stderr, "appctl: %s has a non-hex character\n", path);
            free(data);
            return -1;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    free(data);
    return 0;
}

static int write_all(int fd, const void *data, size_t len) {
    const uint8_t *bytes = (const uint8_t *)data;
    size_t written = 0;
    while (written < len) {
        ssize_t chunk = write(fd, bytes + written, len - written);
        if (chunk < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        written += (size_t)chunk;
    }
    return 0;
}

static int read_all(int fd, void *data, size_t len) {
    uint8_t *bytes = (uint8_t *)data;
    size_t got = 0;
    while (got < len) {
        ssize_t chunk = read(fd, bytes + got, len - got);
        if (chunk < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (chunk == 0) return -1;
        got += (size_t)chunk;
    }
    return 0;
}

static const char *socket_path(const char *flag) {
    if (flag && flag[0]) return flag;
    const char *env = getenv("EDGE_UDS_SOCK");
    if (env && env[0]) return env;
    env = getenv("EDGEC_APPCTL_SOCK");
    return (env && env[0]) ? env : CTL_DEFAULT_SOCK;
}

/* Parse the response head for the status code and Content-Length. */
static int parse_response_head(const char *head, size_t *body_len) {
    int status = 0;
    if (sscanf(head, "HTTP/%*d.%*d %d", &status) != 1) return 0;
    *body_len = 0;
    const char *line = strstr(head, "\r\n");
    while (line && line[2]) {
        line += 2;
        if (strncasecmp(line, "Content-Length:", 15) == 0) {
            *body_len = (size_t)strtoul(line + 15, NULL, 10);
        }
        const char *next = strstr(line, "\r\n");
        if (!next) break;
        line = next;
    }
    return status;
}

static int ctl_call(const char *sock, const char *method, const char *path, const char *body,
                    size_t body_len, int *status, char **response) {
    *status = 0;
    *response = NULL;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "appctl: socket: %s\n", strerror(errno));
        return -1;
    }
    struct timeval timeout = {.tv_sec = 30, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "appctl: socket path is too long\n");
        close(fd);
        return -1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fprintf(stderr, "appctl: cannot connect to %s: %s\n", sock, strerror(errno));
        close(fd);
        return -1;
    }

    char head[512];
    int n = snprintf(head, sizeof(head),
                     "%s %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n"
                     "Content-Type: application/json\r\nContent-Length: %zu\r\n\r\n",
                     method, path, body_len);
    if (n <= 0 || (size_t)n >= sizeof(head) ||
        write_all(fd, head, (size_t)n) != 0 ||
        (body_len && write_all(fd, body, body_len) != 0)) {
        fprintf(stderr, "appctl: send failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }

    sb_t raw = {0};
    char chunk[512];
    char *header_end = NULL;
    size_t body_start = 0;
    size_t response_len = 0;
    int status_code = 0;
    for (;;) {
        ssize_t got = read(fd, chunk, sizeof(chunk));
        if (got < 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "appctl: read failed: %s\n", strerror(errno));
            free(raw.data);
            close(fd);
            return -1;
        }
        if (got == 0) break;
        sb_add(&raw, chunk, (size_t)got);
        if (!header_end) {
            header_end = strstr(raw.data, "\r\n\r\n");
            if (header_end) {
                body_start = (size_t)(header_end - raw.data) + 4;
                status_code = parse_response_head(raw.data, &response_len);
                if (status_code == 0) break;
            }
        }
        if (header_end && raw.len >= body_start + response_len) break;
        if (raw.len > CTL_MAX_BODY + 4096) break;
    }
    close(fd);
    if (!header_end || status_code == 0) {
        fprintf(stderr, "appctl: malformed response\n");
        free(raw.data);
        return -1;
    }
    if (response_len > CTL_MAX_BODY) {
        fprintf(stderr, "appctl: response too large\n");
        free(raw.data);
        return -1;
    }
    if (raw.len < body_start + response_len) {
        fprintf(stderr, "appctl: truncated response\n");
        free(raw.data);
        return -1;
    }
    char *text = malloc(response_len + 1);
    if (!text) {
        free(raw.data);
        return -1;
    }
    memcpy(text, raw.data + body_start, response_len);
    text[response_len] = '\0';
    free(raw.data);

    *status = status_code;
    *response = text;
    return 0;
}

static int report(int status, char *response) {
    if (response) printf("%s\n", response);
    int ok = status >= 200 && status < 300;
    free(response);
    return ok ? 0 : 2;
}

static int usage(void) {
    fprintf(stderr,
            "usage (all commands accept --sock PATH):\n"
            "  appctl install <pkg> [--key PUB] [--idempotency-key ID]\n"
            "  appctl grant <app> <cap> --scope SCOPE_JSON [--purpose P]\n"
            "               [--expires UNIX_TS] [--max-sensitivity N] [--actor A]\n"
            "  appctl revoke <app> <cap>\n"
            "  appctl start|stop|rollback <app>\n"
            "  appctl uninstall <app> [--disposition keep|purge|export] [--export-path FILE]\n"
            "  appctl upgrade <app> <pkg>\n"
            "  appctl status [<app>]\n"
            "  appctl settings set <app> <key> <json-value>\n"
            "  appctl time [--trust]\n"
            "  appctl snapshot\n"
            "  appctl list | grants [--app ID]\n");
    return 1;
}

static int parse_positionals(int argc, char **argv, int max_pos, const char **pos, int *pos_count,
                             const char *const *names, const char **values, int count) {
    int p = 0;
    for (int i = 2; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] == '-') {
            if (i + 1 >= argc) return -1;
            int found = -1;
            for (int n = 0; n < count; n++) {
                if (strcmp(argv[i], names[n]) == 0) found = n;
            }
            if (found < 0 || values[found]) return -1;
            values[found] = argv[i + 1];
            i++;
        } else {
            if (p >= max_pos) return -1;
            pos[p++] = argv[i];
        }
    }
    *pos_count = p;
    return 0;
}

static int simple_lifecycle(int argc, char **argv, const char *route, const char *const *names,
                            const char **values, int count, int with_disposition) {
    const char *pos[1] = {0};
    int pos_count = 0;
    if (parse_positionals(argc, argv, 1, pos, &pos_count, names, values, count) != 0 ||
        pos_count != 1) {
        return usage();
    }

    sb_t body = {0};
    sb_adds(&body, "{\"app_id\":");
    sb_add_json_string(&body, pos[0]);
    if (with_disposition) {
        sb_adds(&body, ",\"disposition\":");
        sb_add_json_string(&body, values[0] ? values[0] : "keep");
    }
    sb_adds(&body, "}");

    const char *sock = values[count - 1];
    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(sock), "POST", route, body.data, body.len, &status, &response) != 0) {
        free(body.data);
        return 1;
    }
    free(body.data);
    return report(status, response);
}

static int cmd_start(int argc, char **argv) {
    const char *names[] = {"--sock"};
    const char *values[1] = {0};
    return simple_lifecycle(argc, argv, "/api/v1/apps/start", names, values, 1, 0);
}

static int cmd_stop(int argc, char **argv) {
    const char *names[] = {"--sock"};
    const char *values[1] = {0};
    return simple_lifecycle(argc, argv, "/api/v1/apps/stop", names, values, 1, 0);
}

static int cmd_rollback(int argc, char **argv) {
    const char *names[] = {"--sock"};
    const char *values[1] = {0};
    return simple_lifecycle(argc, argv, "/api/v1/apps/rollback", names, values, 1, 0);
}

static int cmd_uninstall(int argc, char **argv) {
    const char *names[] = {"--disposition", "--export-path", "--sock"};
    const char *values[3] = {0};
    const char *pos[1] = {0};
    int pos_count = 0;
    if (parse_positionals(argc, argv, 1, pos, &pos_count, names, values, 3) != 0 ||
        pos_count != 1) {
        return usage();
    }
    sb_t body = {0};
    sb_adds(&body, "{\"app_id\":");
    sb_add_json_string(&body, pos[0]);
    sb_adds(&body, ",\"disposition\":");
    sb_add_json_string(&body, values[0] ? values[0] : "keep");
    if (values[1]) {
        sb_adds(&body, ",\"export_path\":");
        sb_add_json_string(&body, values[1]);
    }
    sb_adds(&body, "}");
    const char *sock = values[2];
    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(sock), "POST", "/api/v1/apps/uninstall", body.data, body.len, &status,
                 &response) != 0) {
        free(body.data);
        return 1;
    }
    free(body.data);
    return report(status, response);
}

static int cmd_time(int argc, char **argv) {
    int trust = 0;
    const char *sock = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--trust") == 0) {
            trust = 1;
        } else if (strcmp(argv[i], "--sock") == 0 && i + 1 < argc) {
            sock = argv[++i];
        } else {
            return usage();
        }
    }
    int status = 0;
    char *response = NULL;
    const char *body = trust ? "{\"epoch_ms\":0}" : NULL;
    if (ctl_call(socket_path(sock), trust ? "POST" : "GET", "/api/v1/system/time", body,
                 body ? strlen(body) : 0, &status, &response) != 0) {
        return 1;
    }
    return report(status, response);
}

static int cmd_install(int argc, char **argv) {
    const char *names[] = {"--key", "--idempotency-key", "--sock"};
    const char *values[3] = {0};
    const char *pos[1] = {0};
    int pos_count = 0;
    if (parse_positionals(argc, argv, 1, pos, &pos_count, names, values, 3) != 0 || pos_count != 1) {
        return usage();
    }

    uint8_t *package = NULL;
    size_t package_len = 0;
    if (read_file(pos[0], &package, &package_len) != 0) return 1;

    uint8_t pubkey[32];
    if (values[0]) {
        /* The server now verifies only against its built-in keyring; keep
         * --key accepted for CLI compatibility but never send the key in the
         * request body (a request-supplied trust anchor is rejected). */
        if (load_public_key(values[0], pubkey) != 0) {
            free(package);
            return 1;
        }
    }

    sb_t body = {0};
    sb_adds(&body, "{\"package_hex\":\"");
    sb_add_hex(&body, package, package_len);
    sb_adds(&body, "\"");
    if (values[1]) {
        sb_adds(&body, ",\"idempotency_key\":");
        sb_add_json_string(&body, values[1]);
    }
    sb_adds(&body, "}");
    free(package);

    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(values[2]), "POST", "/api/v1/apps/package", body.data, body.len,
                 &status, &response) != 0) {
        free(body.data);
        return 1;
    }
    free(body.data);
    return report(status, response);
}

static int cmd_upgrade(int argc, char **argv) {
    const char *names[] = {"--idempotency-key", "--sock"};
    const char *values[2] = {0};
    const char *pos[2] = {0};
    int pos_count = 0;
    if (parse_positionals(argc, argv, 2, pos, &pos_count, names, values, 2) != 0 || pos_count != 2) {
        return usage();
    }

    uint8_t *package = NULL;
    size_t package_len = 0;
    if (read_file(pos[1], &package, &package_len) != 0) return 1;

    sb_t body = {0};
    sb_adds(&body, "{\"app_id\":");
    sb_add_json_string(&body, pos[0]);
    sb_adds(&body, ",\"package_hex\":\"");
    sb_add_hex(&body, package, package_len);
    sb_adds(&body, "\"");
    if (values[0]) {
        sb_adds(&body, ",\"idempotency_key\":");
        sb_add_json_string(&body, values[0]);
    }
    sb_adds(&body, "}");
    free(package);

    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(values[1]), "POST", "/api/v1/apps/upgrade_package", body.data,
                 body.len, &status, &response) != 0) {
        free(body.data);
        return 1;
    }
    free(body.data);
    return report(status, response);
}

static int valid_app_id_arg(const char *id) {
    if (!id || !id[0]) return 0;
    size_t len = strlen(id);
    if (len > 63 || strcmp(id, ".") == 0 || strstr(id, "..") != NULL) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = id[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == '-') {
            continue;
        }
        return 0;
    }
    return 1;
}

static int parse_uint_arg(const char *text, unsigned long long max, unsigned long long *out) {
    if (!text || !text[0] || !out) return 0;
    unsigned long long value = 0;
    for (const char *p = text; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        unsigned digit = (unsigned)(*p - '0');
        if (value > (max - digit) / 10ULL) return 0;
        value = value * 10ULL + digit;
    }
    *out = value;
    return 1;
}

static int cmd_grant(int argc, char **argv) {
    const char *names[] = {"--scope", "--purpose", "--expires", "--max-sensitivity", "--actor",
                           "--sock"};
    const char *values[6] = {0};
    const char *pos[2] = {0};
    int pos_count = 0;
    if (parse_positionals(argc, argv, 2, pos, &pos_count, names, values, 6) != 0 || pos_count != 2 ||
        !values[0]) {
        return usage();
    }
    unsigned long long expires_at = 0;
    unsigned long long sensitivity_max = 0;
    if (values[2] && !parse_uint_arg(values[2], ULLONG_MAX, &expires_at)) return usage();
    if (values[2] && expires_at > APPCTL_EXPIRES_SAFE_MAX) expires_at = APPCTL_EXPIRES_SAFE_MAX;
    if (values[3] && !parse_uint_arg(values[3], 255ULL, &sensitivity_max)) return usage();

    sb_t body = {0};
    sb_adds(&body, "{\"app_id\":");
    sb_add_json_string(&body, pos[0]);
    sb_adds(&body, ",\"capability\":");
    sb_add_json_string(&body, pos[1]);
    sb_adds(&body, ",\"scope\":");
    sb_add_json_string(&body, values[0]);
    if (values[1]) {
        sb_adds(&body, ",\"purpose\":");
        sb_add_json_string(&body, values[1]);
    }
    if (values[2]) {
        char number[32];
        snprintf(number, sizeof(number), "%llu", expires_at);
        sb_adds(&body, ",\"expires_at\":");
        sb_adds(&body, number);
    }
    if (values[3]) {
        char number[32];
        snprintf(number, sizeof(number), "%llu", sensitivity_max);
        sb_adds(&body, ",\"sensitivity_max\":");
        sb_adds(&body, number);
    }
    if (values[4]) {
        sb_adds(&body, ",\"actor\":");
        sb_add_json_string(&body, values[4]);
    }
    sb_adds(&body, "}");

    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(values[5]), "POST", "/api/v1/apps/grant", body.data, body.len, &status,
                 &response) != 0) {
        free(body.data);
        return 1;
    }
    free(body.data);
    return report(status, response);
}

static int cmd_revoke(int argc, char **argv) {
    const char *names[] = {"--sock"};
    const char *values[1] = {0};
    const char *pos[2] = {0};
    int pos_count = 0;
    if (parse_positionals(argc, argv, 2, pos, &pos_count, names, values, 1) != 0 || pos_count != 2) {
        return usage();
    }

    sb_t body = {0};
    sb_adds(&body, "{\"app_id\":");
    sb_add_json_string(&body, pos[0]);
    sb_adds(&body, ",\"capability\":");
    sb_add_json_string(&body, pos[1]);
    sb_adds(&body, "}");

    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(values[0]), "POST", "/api/v1/apps/revoke_grant", body.data, body.len,
                 &status, &response) != 0) {
        free(body.data);
        return 1;
    }
    free(body.data);
    return report(status, response);
}

static int cmd_status(int argc, char **argv) {
    const char *names[] = {"--sock"};
    const char *values[1] = {0};
    const char *pos[1] = {0};
    int pos_count = 0;
    if (parse_positionals(argc, argv, 1, pos, &pos_count, names, values, 1) != 0 || pos_count > 1) {
        return usage();
    }

    char route[256];
    int n;
    if (pos_count == 1) {
        if (!valid_app_id_arg(pos[0])) return usage();
        n = snprintf(route, sizeof(route), "/api/v1/apps/status/%s", pos[0]);
    } else {
        n = snprintf(route, sizeof(route), "/api/v1/apps/status");
    }
    if (n < 0 || (size_t)n >= sizeof(route)) {
        fprintf(stderr, "appctl: status route too long\n");
        return 1;
    }
    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(values[0]), "GET", route, NULL, 0, &status, &response) != 0) return 1;
    return report(status, response);
}

static int cmd_snapshot(int argc, char **argv) {
    const char *names[] = {"--sock"};
    const char *values[1] = {0};
    if (parse_positionals(argc, argv, 0, NULL, (int[]){0}, names, values, 1) != 0) return usage();
    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(values[0]), "POST", "/api/v1/apps/snapshot", "", 0, &status,
                 &response) != 0) {
        return 1;
    }
    return report(status, response);
}

static int cmd_list(int argc, char **argv) {
    const char *names[] = {"--sock"};
    const char *values[1] = {0};
    if (parse_positionals(argc, argv, 0, NULL, (int[]){0}, names, values, 1) != 0) return usage();
    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(values[0]), "GET", "/api/v1/apps/list", NULL, 0, &status, &response) !=
        0) {
        return 1;
    }
    return report(status, response);
}

static int cmd_grants(int argc, char **argv) {
    const char *names[] = {"--app", "--sock"};
    const char *values[2] = {0};
    if (parse_positionals(argc, argv, 0, NULL, (int[]){0}, names, values, 2) != 0) return usage();

    sb_t body = {0};
    sb_adds(&body, "{");
    if (values[0]) {
        sb_adds(&body, "\"app_id\":");
        sb_add_json_string(&body, values[0]);
    }
    sb_adds(&body, "}");

    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(values[1]), "POST", "/api/v1/apps/grants", body.data, body.len, &status,
                 &response) != 0) {
        free(body.data);
        return 1;
    }
    free(body.data);
    return report(status, response);
}

/* Validate that text is exactly one JSON value (optional surrounding whitespace). */
typedef struct {
    const char *p;
    int depth;
} json_cursor_t;

static void json_skip_ws(json_cursor_t *c) {
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n') c->p++;
}

static int json_is_hex(char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

static int json_parse_string(json_cursor_t *c) {
    if (*c->p != '"') return 0;
    c->p++;
    while (*c->p) {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '"') return 1;
        if (ch < 0x20) return 0;
        if (ch != '\\') continue;
        char esc = *c->p++;
        if (!esc) return 0;
        if (esc == 'u') {
            for (int i = 0; i < 4; i++) {
                if (!json_is_hex(*c->p)) return 0;
                c->p++;
            }
        } else if (esc != '"' && esc != '\\' && esc != '/' && esc != 'b' && esc != 'f' &&
                   esc != 'n' && esc != 'r' && esc != 't') {
            return 0;
        }
    }
    return 0;
}

static int json_parse_number(json_cursor_t *c) {
    if (*c->p == '-') c->p++;
    if (*c->p == '0') {
        c->p++;
        if (*c->p >= '0' && *c->p <= '9') return 0;
    } else if (*c->p >= '1' && *c->p <= '9') {
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    } else {
        return 0;
    }
    if (*c->p == '.') {
        c->p++;
        if (!(*c->p >= '0' && *c->p <= '9')) return 0;
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    }
    if (*c->p == 'e' || *c->p == 'E') {
        c->p++;
        if (*c->p == '+' || *c->p == '-') c->p++;
        if (!(*c->p >= '0' && *c->p <= '9')) return 0;
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    }
    return 1;
}

static int json_parse_value(json_cursor_t *c);

static int json_parse_array(json_cursor_t *c) {
    c->p++;
    json_skip_ws(c);
    if (*c->p == ']') {
        c->p++;
        return 1;
    }
    for (;;) {
        json_skip_ws(c);
        if (!json_parse_value(c)) return 0;
        json_skip_ws(c);
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == ']') {
            c->p++;
            return 1;
        }
        return 0;
    }
}

static int json_parse_object(json_cursor_t *c) {
    c->p++;
    json_skip_ws(c);
    if (*c->p == '}') {
        c->p++;
        return 1;
    }
    for (;;) {
        json_skip_ws(c);
        if (!json_parse_string(c)) return 0;
        json_skip_ws(c);
        if (*c->p != ':') return 0;
        c->p++;
        json_skip_ws(c);
        if (!json_parse_value(c)) return 0;
        json_skip_ws(c);
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == '}') {
            c->p++;
            return 1;
        }
        return 0;
    }
}

static int json_parse_value(json_cursor_t *c) {
    if (c->depth >= 32) return 0;
    json_skip_ws(c);
    char ch = *c->p;
    if (ch == '"') return json_parse_string(c);
    if (ch == '{' || ch == '[') {
        c->depth++;
        int ok = ch == '{' ? json_parse_object(c) : json_parse_array(c);
        c->depth--;
        return ok;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) return json_parse_number(c);
    if (strncmp(c->p, "true", 4) == 0) {
        c->p += 4;
        return 1;
    }
    if (strncmp(c->p, "false", 5) == 0) {
        c->p += 5;
        return 1;
    }
    if (strncmp(c->p, "null", 4) == 0) {
        c->p += 4;
        return 1;
    }
    return 0;
}

static int json_single_value(const char *text) {
    if (!text) return 0;
    json_cursor_t c = {.p = text, .depth = 0};
    if (!json_parse_value(&c)) return 0;
    json_skip_ws(&c);
    return *c.p == '\0';
}

/* The value is raw JSON text; the product validates it against the schema. */
static int cmd_settings(int argc, char **argv) {
    if (argc < 3 || strcmp(argv[2], "set") != 0) return usage();
    const char *pos[3] = {0};
    const char *sock = NULL;
    int count = 0;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--sock") == 0 && i + 1 < argc) {
            sock = argv[++i];
        } else if (count < 3) {
            pos[count++] = argv[i];
        } else {
            return usage();
        }
    }
    if (count != 3) return usage();
    if (!json_single_value(pos[2])) return usage();

    sb_t body = {0};
    sb_adds(&body, "{\"app_id\":");
    sb_add_json_string(&body, pos[0]);
    sb_adds(&body, ",\"key\":");
    sb_add_json_string(&body, pos[1]);
    sb_adds(&body, ",\"value\":");
    sb_adds(&body, pos[2]);
    sb_adds(&body, "}");

    int status = 0;
    char *response = NULL;
    if (ctl_call(socket_path(sock), "POST", "/api/v1/apps/settings/set", body.data, body.len,
                 &status, &response) != 0) {
        free(body.data);
        return 1;
    }
    free(body.data);
    return report(status, response);
}

typedef struct {
    const char *name;
    int (*run)(int argc, char **argv);
} appctl_command_t;

static const appctl_command_t k_commands[] = {
    {"install", cmd_install}, {"time", cmd_time},   {"status", cmd_status},
    {"list", cmd_list},       {"start", cmd_start}, {"stop", cmd_stop},
    {"rollback", cmd_rollback}, {"uninstall", cmd_uninstall}, {"upgrade", cmd_upgrade},
    {"grant", cmd_grant},     {"revoke", cmd_revoke}, {"grants", cmd_grants},
    {"snapshot", cmd_snapshot}, {"settings", cmd_settings},
};

int main(int argc, char **argv) {
    if (argc < 2) return usage();
    for (size_t i = 0; i < sizeof(k_commands) / sizeof(k_commands[0]); i++) {
        if (strcmp(argv[1], k_commands[i].name) == 0) return k_commands[i].run(argc, argv);
    }
    return usage();
}
