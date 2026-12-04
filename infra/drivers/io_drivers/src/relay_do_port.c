#include "relay_do_port.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void relay_do_port_init(relay_do_port_t *port, const relay_do_backend_t *backend) {
    if (!port) return;
    memset(port, 0, sizeof(*port));
    if (backend) port->backend = *backend;
}

int relay_do_port_execute(void *ctx, const edge_relay_command_t *cmd) {
    relay_do_port_t *port = (relay_do_port_t *)ctx;
    if (!port || !port->backend.set_do || !cmd) return -1;
    bool on = (cmd->action == EDGE_RELAY_CLOSE);
    return port->backend.set_do(port->backend.ctx, cmd->meter_addr, cmd->do_channel, on);
}

typedef struct {
    char base[256];
} relay_do_sysfs_ctx_t;

static relay_do_sysfs_ctx_t g_sysfs_ctx;

static int _sysfs_set_do(void *ctx, const char *meter_addr, uint8_t channel, bool on) {
    (void)meter_addr; /* 本地 DO 用通道号寻址；表地址只用于审计。 */
    relay_do_sysfs_ctx_t *c = (relay_do_sysfs_ctx_t *)ctx;
    if (!c || channel > 63) return -1;
    char path[320];
    if (snprintf(path, sizeof(path), "%s/relay%u/value", c->base, (unsigned)channel) >=
        (int)sizeof(path)) {
        return -1;
    }
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const char *val = on ? "1\n" : "0\n";
    ssize_t wrote = write(fd, val, 2);
    close(fd);
    if (wrote != 2) return -1;
    /* 回读验证：写成功不等于硬件到位。 */
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[8] = {0};
    ssize_t got = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (got < 1) return -1;
    return (buf[0] == (on ? '1' : '0')) ? 0 : -1;
}

int relay_do_sysfs_backend_init(relay_do_backend_t *out, const char *base) {
    if (!out || !base || !base[0] || strlen(base) >= sizeof(g_sysfs_ctx.base)) return -1;
    struct stat st;
    if (stat(base, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    memcpy(g_sysfs_ctx.base, base, strlen(base) + 1);
    out->ctx = &g_sysfs_ctx;
    out->set_do = _sysfs_set_do;
    return 0;
}
