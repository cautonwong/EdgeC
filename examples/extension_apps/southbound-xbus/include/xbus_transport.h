/**
 * @file xbus_transport.h
 * @brief XBus fd 传输抽象：串口 / 流式 socket、链路状态机、可注入时钟退避。
 *
 * 安全边界（fail-closed，不开裸 IO 后门）：
 *   - 传输层永不 open() 设备路径、永不 connect() 地址；只接受调用方已授予/
 *     已连接的 fd，或调用方提供的 reconnect 回调返回的新 fd。
 *   - init 校验 fd 类型（拒绝普通文件/目录）、配置组合与 termios/socket 选项；
 *     任何请求的选项失败（例如 pty 上的 TIOCSRS485、AF_UNIX 上的 TCP_NODELAY）
 *     都是 init / 重连错误，不静默忽略。
 *   - init 成功即接管 fd 所有权（close() 关闭 fd）；init 失败不接管，调用方
 *     仍负责关闭 fd。
 *
 * 时钟：
 *   - tx/rx 的超时（write_timeout_ms / rx timeout_ms）使用真实 CLOCK_MONOTONIC；
 *   - tick(now_ms) 的退避调度使用调用方注入的 now_ms（可用虚拟时钟测试）。
 *
 * 零堆分配、无全局可写状态；状态全部在调用方提供/持有的结构体内。
 */
#ifndef XBUS_TRANSPORT_H
#define XBUS_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#include "xbus.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    XBUS_TRANSPORT_AUTO = 0,
    XBUS_TRANSPORT_SERIAL = 1,
    XBUS_TRANSPORT_STREAM = 2,
} xbus_transport_kind_t;

typedef enum {
    XBUS_PARITY_NONE = 0,
    XBUS_PARITY_EVEN = 1,
    XBUS_PARITY_ODD = 2,
} xbus_parity_t;

typedef struct {
    xbus_transport_kind_t kind;
    uint32_t baud;            /* 9600..921600 标准 Bxxx 表内 */
    uint8_t data_bits;        /* 7 或 8 */
    xbus_parity_t parity;     /* NONE / EVEN / ODD */
    uint8_t stop_bits;        /* 1 或 2 */
    uint8_t rs485;            /* 0/1；SERIAL 下 ioctl(TIOCSRS485)，失败即错误 */
    uint8_t tcp_nodelay;      /* 0/1；STREAM 下 setsockopt(TCP_NODELAY) */
    uint32_t write_timeout_ms;
    uint32_t backoff_initial_ms;
    uint32_t backoff_max_ms;
} xbus_transport_cfg_t;

typedef struct {
    uint64_t tx_bytes;
    uint64_t rx_bytes;
    uint32_t tx_timeouts;
    uint32_t link_down_events;
    uint32_t reconnect_attempts;
    uint32_t reconnect_success;
    uint32_t current_backoff_ms;
} xbus_transport_stats_t;

/* Reconnect callback: return a new caller-connected fd (>= 0), or < 0 on
 * failure. The transport configures and then owns a successful fd; an fd
 * whose configuration fails is closed by the transport before backing off. */
typedef int (*xbus_reconnect_cb_t)(void *ctx);

enum {
    XBUS_TR_OK = 0,
    XBUS_TR_ERR_ARG = -101,
    XBUS_TR_ERR_CONFIG = -102,
    XBUS_TR_ERR_IO = -103,
    XBUS_TR_ERR_TIMEOUT = -104,
    XBUS_TR_ERR_LINK_DOWN = -105,
};

typedef struct {
    int fd;                 /* owned when owns_fd != 0; -1 when closed */
    int owns_fd;
    int resolved_kind;      /* XBUS_TRANSPORT_SERIAL or XBUS_TRANSPORT_STREAM */
    xbus_transport_cfg_t cfg;
    xbus_reconnect_cb_t reconnect_cb;
    void *cb_ctx;
    int link_down;
    int retry_scheduled;
    uint64_t next_retry_ms;
    uint32_t backoff_ms;
    xbus_transport_stats_t stats;
} xbus_transport_t;

/* Default config: AUTO, 115200 8N1, no rs485/tcp_nodelay,
 * write_timeout 1000ms, backoff 100ms..5000ms. */
xbus_transport_cfg_t xbus_transport_cfg_default(void);

/* Validate config + fd and configure raw termios / socket options.
 * Takes fd ownership only on XBUS_TR_OK. Fail-closed: unsupported baud,
 * invalid data/parity/stop, SERIAL on non-tty, STREAM on tty, regular file
 * or directory, rs485 ioctl failure, tcp_nodelay setsockopt failure all
 * return negative errors. */
int xbus_transport_init(xbus_transport_t *t, int fd,
                        const xbus_transport_cfg_t *cfg,
                        xbus_reconnect_cb_t reconnect_cb, void *cb_ctx);

/* Write-all with poll(POLLOUT) and write_timeout_ms deadline (EINTR retried,
 * partial writes continued). Returns XBUS_TR_ERR_TIMEOUT on deadline expiry
 * (stats.tx_timeouts++), XBUS_TR_ERR_LINK_DOWN on EPIPE/ECONNRESET/EIO and
 * marks the link down. */
int xbus_transport_tx(xbus_transport_t *t, const uint8_t *data, size_t len);

/* Returns >0 bytes read, 0 on timeout, or negative error. read()==0 (EOF),
 * POLLHUP/POLLERR, EIO/ECONNRESET mark the link down and return
 * XBUS_TR_ERR_LINK_DOWN. Once down, rx returns XBUS_TR_ERR_LINK_DOWN
 * immediately (no poll, no busy loop). */
int xbus_transport_rx(xbus_transport_t *t, uint8_t *buf, size_t cap,
                      uint32_t timeout_ms);

/* Advance link recovery using the injected now_ms clock. Returns 0 when the
 * link is up, XBUS_TR_ERR_LINK_DOWN while down. Down links schedule retries
 * with exponential backoff (initial doubling, capped at max):
 *   - with reconnect_cb: attempt only at retry deadlines; cb failure or
 *     reconfiguration failure (fd closed) doubles backoff;
 *   - without reconnect_cb: SERIAL reconfigures/tcflush on the same fd;
 *     STREAM stays DOWN (never fakes recovery).
 * Successful recovery resets backoff and stats.current_backoff_ms to 0. */
int xbus_transport_tick(xbus_transport_t *t, uint64_t now_ms);

int xbus_transport_link_up(const xbus_transport_t *t);

/* Close the owned fd (idempotent). Does not close a fd if init failed. */
void xbus_transport_close(xbus_transport_t *t);

const char *xbus_transport_strerror(int rc);

/* ---- 与主站胶水 ---- */
typedef struct {
    xbus_master_t *master;
    xbus_transport_t *transport;
} xbus_link_t;

void xbus_link_init(xbus_link_t *link, xbus_master_t *master,
                    xbus_transport_t *transport);
/* xbus_master_t tx callback adapter; returns ==0 on success. */
int xbus_link_tx(void *ctx, const uint8_t *data, size_t len);
/* Drain available rx bytes byte-by-byte into master (short 1ms poll wait to
 * bound CPU), then tick transport and master. Returns 1 if link up else 0. */
int xbus_link_pump(xbus_link_t *link, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* XBUS_TRANSPORT_H */
