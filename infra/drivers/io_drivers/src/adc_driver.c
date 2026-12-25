#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "adc_driver.h"
#include "edge_log.h"

#define MAX_ADC_BUFFERS 16
#define MAX_ADC_BLOCK_SIZE (1024u * 1024u)
_Static_assert(MAX_ADC_BLOCK_SIZE <= SIZE_MAX / sizeof(float),
               "MAX_ADC_BLOCK_SIZE must not overflow float byte size");

typedef struct {
    int fds[MAX_ADC_BUFFERS];
    void *ptrs[MAX_ADC_BUFFERS];
    size_t block_size;
    int buffer_count;
} adc_client_ctx_t;

/**
 * @brief 处理来自 Python 仿真器的高频数据流 (Task 5.6)
 */
/**
 * @brief 处理来自 Python 仿真器的高频数据流 (Task 5.6)
 */
extern volatile bool g_adc_running;

/* 取出 msg 中至多一个 SCM_RIGHTS FD，其余 FD 立即关闭，避免多 FD/截断帧泄漏。 */
static int drain_scm_rights(struct msghdr *msg) {
    int kept_fd = -1;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(msg); cmsg != NULL;
         cmsg = CMSG_NXTHDR(msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) continue;
        if (cmsg->cmsg_len < CMSG_LEN(0)) continue;
        size_t data_len = (size_t)cmsg->cmsg_len - CMSG_LEN(0);
        size_t fd_count = data_len / sizeof(int);
        const uint8_t *data = CMSG_DATA(cmsg);
        for (size_t i = 0; i < fd_count; i++) {
            int fd = -1;
            memcpy(&fd, data + i * sizeof(int), sizeof(fd));
            if (fd < 0) continue;
            if (kept_fd < 0) {
                kept_fd = fd;
            } else {
                close(fd);
            }
        }
    }
    return kept_fd;
}

void adc_driver_handle_connection(int sock_fd, const adc_bus_port_t *bus) {
    if (!bus) return;
    adc_client_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    for (int i = 0; i < MAX_ADC_BUFFERS; i++) {
        ctx.fds[i] = -1;
        ctx.ptrs[i] = NULL;
    }

    // [Nexus] 回归阻塞模式。ADC 线程是独立物理线程，阻塞读可以获得最低延迟。
    int flags = fcntl(sock_fd, F_GETFL, 0);
    fcntl(sock_fd, F_SETFL, flags & ~O_NONBLOCK);

    // 1. 握手：读取元数据
    struct {
        uint32_t block_size;
        uint32_t buffer_count;
    } meta;

    // 握手期间使用超时逻辑
    struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
    setsockopt(sock_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (read(sock_fd, &meta, sizeof(meta)) != sizeof(meta)) {
        LOG_ERROR(LOG_CAT_BUS, "ADC Driver: Handshake failed or timed out");
        close(sock_fd);
        return;
    }
    if (meta.block_size == 0 || meta.block_size > MAX_ADC_BLOCK_SIZE ||
        meta.buffer_count == 0 || meta.buffer_count > MAX_ADC_BUFFERS) {
        LOG_ERROR(LOG_CAT_BUS, "ADC Driver: invalid handshake (block_size=%u, buffer_count=%u)",
                  meta.block_size, meta.buffer_count);
        close(sock_fd);
        return;
    }

    // 握手成功后恢复无限等待 (由 g_adc_running 控制退出)
    tv.tv_sec = 0;
    setsockopt(sock_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    ctx.block_size = meta.block_size;
    ctx.buffer_count = (int)meta.buffer_count;
    printf("[ADC-DRV] Handshake: BlockSize=%zu, Buffers=%d\n", ctx.block_size, ctx.buffer_count);

    // 2. 接收循环
    while (g_adc_running) {
        PipeMsg header_msg;
        memset(&header_msg, 0, sizeof(header_msg));
        struct msghdr msg = {0};
        struct iovec iov[1];
        union {
            struct cmsghdr align;
            char buf[CMSG_SPACE(sizeof(int))];
        } control;
        memset(&control, 0, sizeof(control));

        iov[0].iov_base = &header_msg;
        iov[0].iov_len = sizeof(header_msg);
        msg.msg_iov = iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control.buf;
        msg.msg_controllen = sizeof(control.buf);

        ssize_t n = recvmsg(sock_fd, &msg, MSG_CMSG_CLOEXEC);
        int received_fd = drain_scm_rights(&msg);
        if (n < 0) {
            if (received_fd >= 0) close(received_fd);
            if (errno == EINTR) continue;
            LOG_WARN(LOG_CAT_BUS, "ADC Driver: Recv error (%s)", strerror(errno));
            break;
        } else if (n == 0) {
            if (received_fd >= 0) close(received_fd);
            LOG_INFO(LOG_CAT_BUS, "ADC Driver: Python simulator closed connection.");
            break;
        } else if ((msg.msg_flags & MSG_CTRUNC) != 0 ||
                   n != (ssize_t)sizeof(header_msg)) {
            if (received_fd >= 0) close(received_fd);
            LOG_WARN(LOG_CAT_BUS, "ADC Driver: truncated frame (%zd bytes%s)", n,
                     (msg.msg_flags & MSG_CTRUNC) != 0 ? ", control truncated" : "");
            break;
        }
        if (received_fd < 0) continue;

        // 我们通过 header_msg 最后的 4 字节负载传递 buffer_idx
        uint32_t buf_idx = 0;
        memcpy(&buf_idx, ((const uint8_t *)&header_msg) + 60, sizeof(buf_idx));
        buf_idx %= (uint32_t)ctx.buffer_count;

        // [Nexus Fix] 回归一次性映射策略。在高频模式下，频繁 mmap 会导致严重性能问题。
        // 只有当该槽位从未被映射过时，才进行映射。
        if (ctx.ptrs[buf_idx] == NULL) {
            void *mapped = mmap(NULL, ctx.block_size * sizeof(float), PROT_READ, MAP_SHARED,
                                received_fd, 0);
            if (mapped == MAP_FAILED) {
                LOG_WARN(LOG_CAT_BUS, "ADC Driver: mmap failed (%s)", strerror(errno));
                ctx.ptrs[buf_idx] = NULL;
                ctx.fds[buf_idx] = -1;
                close(received_fd);
                continue;
            }
            ctx.fds[buf_idx] = received_fd;
            ctx.ptrs[buf_idx] = mapped;
        } else {
            // 已经映射过，直接关闭重复的 FD 避免资源耗尽。
            // 注意：在 Linux SCM_RIGHTS 中，每次 recvmsg 都会产生一个新的 FD 指向相同文件。
            close(received_fd);
        }

        // 进程内直递：产品在自己的线程里消费样本块（例如 DSP RMS），
        // 不把 fd / 裸指针塞进 stream ring。
        if (ctx.ptrs[buf_idx] != NULL &&
            adc_bus_samples(bus, header_msg.tag_id, (const float *)ctx.ptrs[buf_idx],
                            ctx.block_size) == 0) {
            continue;
        }

        // REF 回退路径：把 FD 注册到 DataHub，指针只在本进程内解释。
        adc_bus_register_ref(bus, header_msg.tag_id, ctx.fds[buf_idx],
                             ctx.block_size * sizeof(float));
        header_msg.type = PIPEMSG_TYPE_REF;
        header_msg.payload.ref.ptr = ctx.ptrs[buf_idx];
        header_msg.payload.ref.len = ctx.block_size;
        header_msg.payload.ref.fd = ctx.fds[buf_idx];

        // 3. 发布到 DataHub
        adc_bus_publish(bus, &header_msg);
    }

    // 清理
    for (int i = 0; i < MAX_ADC_BUFFERS; i++) {
        if (ctx.ptrs[i]) munmap(ctx.ptrs[i], ctx.block_size * sizeof(float));
        if (ctx.fds[i] >= 0) close(ctx.fds[i]);
    }
    close(sock_fd);
}