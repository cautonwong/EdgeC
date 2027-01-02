#define _GNU_SOURCE

#include "helper_payload.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "edge_launcher_port.h"
#include "helper_request.h"

#ifndef F_GET_SEALS
#define F_GET_SEALS 1034
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x0001
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif
#ifndef F_SEAL_WRITE
#define F_SEAL_WRITE 0x0008
#endif
#ifndef F_SEAL_FULL
#define F_SEAL_FULL (F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE)
#endif

#define HELPER_MAX_PAYLOAD (16u * 1024u * 1024u)
#define HELPER_IO_BUFFER 8192

static uint8_t g_io_buffer[HELPER_IO_BUFFER];

/* ---- fd type checks ------------------------------------------------------ */

static int proc_fd_link(int fd, char *out, size_t cap) {
    char path[64];
    int n = snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    if (n < 0 || (size_t)n >= sizeof(path)) return -1;
    ssize_t len = readlink(path, out, cap - 1);
    if (len <= 0 || (size_t)len >= cap) return -1;
    out[len] = '\0';
    return 0;
}

static int is_memfd(int fd) {
    char link[128];
    if (proc_fd_link(fd, link, sizeof(link)) != 0) return 0;
    return strncmp(link, "/memfd:", 7) == 0;
}

/* Inherited fds must be sockets, character devices, pipes, memfds or
 * anonymous inodes (eventfd). Regular disk files and directories are refused. */
int helper_inherited_fd_allowed(int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0) return 0;
    if (S_ISSOCK(st.st_mode) || S_ISCHR(st.st_mode) || S_ISFIFO(st.st_mode)) return 1;
    if (S_ISREG(st.st_mode)) return is_memfd(fd);
    if ((st.st_mode & S_IFMT) == 0) {
        char link[128];
        if (proc_fd_link(fd, link, sizeof(link)) != 0) return 0;
        return strncmp(link, "anon_inode:", 11) == 0;
    }
    return 0;
}

static int hash_fd(int fd, uint8_t out[32]) {
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) return -1;
    int rc = EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1 ? 0 : -1;
    while (rc == 0) {
        ssize_t n = read(fd, g_io_buffer, sizeof(g_io_buffer));
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            rc = -1;
            break;
        }
        if (EVP_DigestUpdate(ctx, g_io_buffer, (size_t)n) != 1) rc = -1;
    }
    unsigned int len = 0;
    if (rc == 0 && EVP_DigestFinal_ex(ctx, out, &len) != 1) rc = -1;
    if (rc == 0 && len != 32) rc = -1;
    EVP_MD_CTX_free(ctx);
    return rc;
}

static int validate_sealed_memfd(int fd, const uint8_t sha256[32], int require_elf) {
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return EDGEC_LAUNCH_ERR_ARG;
    if (st.st_size <= 0 || (uint64_t)st.st_size > HELPER_MAX_PAYLOAD) return EDGEC_LAUNCH_ERR_ARG;
    if (!is_memfd(fd)) return EDGEC_LAUNCH_ERR_ARG;
    int seals = fcntl(fd, F_GET_SEALS);
    if (seals < 0 || ((uint32_t)seals & (uint32_t)F_SEAL_FULL) != (uint32_t)F_SEAL_FULL) {
        return EDGEC_LAUNCH_ERR_PRIVILEGE;
    }
    if (require_elf) {
        uint8_t magic[4];
        if (pread(fd, magic, sizeof(magic), 0) != (ssize_t)sizeof(magic) ||
            memcmp(magic, "\x7f" "ELF", 4) != 0) {
            return EDGEC_LAUNCH_ERR_SIGNATURE;
        }
    }
    if (lseek(fd, 0, SEEK_SET) != 0) return EDGEC_LAUNCH_ERR_SYSTEM;
    uint8_t digest[32];
    if (hash_fd(fd, digest) != 0) return EDGEC_LAUNCH_ERR_SYSTEM;
    if (lseek(fd, 0, SEEK_SET) != 0) return EDGEC_LAUNCH_ERR_SYSTEM;
    if (CRYPTO_memcmp(digest, sha256, sizeof(digest)) != 0) {
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    return EDGEC_LAUNCH_OK;
}

int helper_validate_sealed_memfd(int fd, const uint8_t sha256[32]) {
    return validate_sealed_memfd(fd, sha256, 1);
}

int helper_validate_sealed_script_memfd(int fd, const uint8_t sha256[32]) {
    return validate_sealed_memfd(fd, sha256, 0);
}

/* ---- sidecar payload materialization ------------------------------------ */

static uint64_t random_nonce(void) {
    uint64_t nonce = 0;
    size_t got = 0;
    while (got < sizeof(nonce)) {
        ssize_t n = getrandom((uint8_t *)&nonce + got, sizeof(nonce) - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        got += (size_t)n;
    }
    if (got == sizeof(nonce)) return nonce;
    struct timespec ts = {0};
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    nonce ^= ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec;
    nonce ^= (uint64_t)getpid() << 16;
    return nonce;
}

static int write_all(int fd, const uint8_t *data, size_t len) {
    while (len) {
        ssize_t n = write(fd, data, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

int helper_materialize_sidecar(const char *apps_root, const char *app_id, int payload_fd,
                               const uint8_t sha256[32], char *out, size_t out_size, int *out_fd) {
    if (!apps_root || !app_id || !out || !out_fd) return EDGEC_LAUNCH_ERR_ARG;
    char root_real[PATH_MAX]; // stack-ok: helper is single-threaded, one spawn at a time
    char dir[PATH_MAX];       // stack-ok: helper is single-threaded, one spawn at a time
    char expected[PATH_MAX];  // stack-ok: helper is single-threaded, one spawn at a time
    if (!realpath(apps_root, root_real)) return EDGEC_LAUNCH_ERR_PATH;
    int n = snprintf(dir, sizeof(dir), "%s/%s", root_real, app_id);
    if (n < 0 || (size_t)n >= sizeof(dir) || !realpath(dir, expected) ||
        strcmp(dir, expected) != 0) {
        return EDGEC_LAUNCH_ERR_PATH;
    }
    int dirfd = open(expected, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dirfd < 0) return EDGEC_LAUNCH_ERR_PATH;
    if (lseek(payload_fd, 0, SEEK_SET) != 0) {
        close(dirfd);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    char tmpname[128];
    int fd = -1;
    for (unsigned attempt = 0; attempt < 16u; attempt++) {
        uint64_t nonce = random_nonce() ^ ((uint64_t)attempt << 56);
        n = snprintf(tmpname, sizeof(tmpname), "app.payload.tmp.%ld.%016llx", (long)getpid(),
                     (unsigned long long)nonce);
        if (n < 0 || (size_t)n >= sizeof(tmpname)) {
            close(dirfd);
            return EDGEC_LAUNCH_ERR_PATH;
        }
        fd = openat(dirfd, tmpname, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0700);
        if (fd >= 0) break;
        if (errno != EEXIST) break;
    }
    if (fd < 0) {
        close(dirfd);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int copy_rc = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1 ? 0 : -1;
    for (;;) {
        if (copy_rc != 0) break;
        ssize_t r = read(payload_fd, g_io_buffer, sizeof(g_io_buffer));
        if (r == 0) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            copy_rc = -1;
            break;
        }
        if (EVP_DigestUpdate(ctx, g_io_buffer, (size_t)r) != 1 ||
            write_all(fd, g_io_buffer, (size_t)r) != 0) {
            copy_rc = -1;
            break;
        }
    }
    unsigned int digest_len = 0;
    uint8_t digest[32];
    if (copy_rc == 0 && EVP_DigestFinal_ex(ctx, digest, &digest_len) != 1) copy_rc = -1;
    EVP_MD_CTX_free(ctx);
    if (copy_rc != 0 || digest_len != sizeof(digest) ||
        CRYPTO_memcmp(digest, sha256, sizeof(digest)) != 0) {
        close(fd);
        unlinkat(dirfd, tmpname, 0);
        close(dirfd);
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    int ok = fchmod(fd, 0755) == 0 && fsync(fd) == 0;
    struct stat written_st;
    if (!ok || fstat(fd, &written_st) != 0 || !S_ISREG(written_st.st_mode) ||
        written_st.st_uid != 0 || (written_st.st_mode & (S_ISUID | S_ISGID)) ||
        (written_st.st_mode & S_IXUSR) == 0) {
        close(fd);
        unlinkat(dirfd, tmpname, 0);
        close(dirfd);
        return EDGEC_LAUNCH_ERR_PATH;
    }
    if (lseek(fd, 0, SEEK_SET) != 0) {
        close(fd);
        unlinkat(dirfd, tmpname, 0);
        close(dirfd);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    uint8_t file_hash[32];
    if (hash_fd(fd, file_hash) != 0 ||
        CRYPTO_memcmp(digest, file_hash, sizeof(file_hash)) != 0) {
        close(fd);
        unlinkat(dirfd, tmpname, 0);
        close(dirfd);
        return EDGEC_LAUNCH_ERR_SIGNATURE;
    }
    if (renameat(dirfd, tmpname, dirfd, "app.payload") != 0) {
        close(fd);
        unlinkat(dirfd, tmpname, 0);
        close(dirfd);
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    char proc_path[48];
    snprintf(proc_path, sizeof(proc_path), "/proc/self/fd/%d", fd);
    int opened = open(proc_path, O_PATH | O_CLOEXEC);
    close(fd);
    close(dirfd);
    struct stat st;
    if (opened < 0 || fstat(opened, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_dev != written_st.st_dev || st.st_ino != written_st.st_ino || st.st_uid != 0 ||
        (st.st_mode & (S_ISUID | S_ISGID)) || (st.st_mode & S_IXUSR) == 0) {
        if (opened >= 0) close(opened);
        return EDGEC_LAUNCH_ERR_PATH;
    }
    int high = fcntl(opened, F_DUPFD_CLOEXEC, 256);
    close(opened);
    if (high < 0) return EDGEC_LAUNCH_ERR_SYSTEM;
    n = snprintf(out, out_size, "%s/app.payload", expected);
    if (n < 0 || (size_t)n >= out_size) {
        close(high);
        return EDGEC_LAUNCH_ERR_PATH;
    }
    *out_fd = high;
    return EDGEC_LAUNCH_OK;
}

