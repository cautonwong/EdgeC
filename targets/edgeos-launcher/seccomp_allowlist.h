#ifndef EDGE_SECCOMP_ALLOWLIST_H
#define EDGE_SECCOMP_ALLOWLIST_H

/* Syscalls absent on a given architecture get an unmatchable number. */
#ifndef __NR_access
#define __NR_access 0x7fffffffu
#endif
#ifndef __NR_open
#define __NR_open 0x7ffffffeu
#endif
#ifndef __NR_openat2
#define __NR_openat2 0x7ffffffdu
#endif
#ifndef __NR_faccessat2
#define __NR_faccessat2 0x7ffffffcu
#endif
#ifndef __NR_arch_prctl
#define __NR_arch_prctl 0x7ffffffbu
#endif
#ifndef __NR_poll
#define __NR_poll 0x7ffffffau
#endif
#ifndef __NR_rseq
#define __NR_rseq 0x7ffffff9u
#endif
#ifndef __NR_fadvise64
#define __NR_fadvise64 0x7ffffff8u
#endif
#ifndef __NR_readlink
#define __NR_readlink 0x7ffffff7u
#endif
#ifndef __NR_readlinkat
#define __NR_readlinkat 0x7ffffff6u
#endif
#ifndef __NR_renameat2
#define __NR_renameat2 0x7ffffff5u
#endif
#ifndef __NR_fchmodat
#define __NR_fchmodat 0x7ffffff4u
#endif
#ifndef __NR_unlink
#define __NR_unlink 0x7ffffff3u
#endif
#ifndef __NR_rename
#define __NR_rename 0x7ffffff2u
#endif
#ifndef __NR_mkdir
#define __NR_mkdir 0x7ffffff1u
#endif
#ifndef __NR_rmdir
#define __NR_rmdir 0x7ffffff0u
#endif

/*
 * Allowlist for app-host/sidecar after the launcher's fexecve. socket/mount/
 * ptrace/bpf/keyctl are absent, so they return EPERM. clone is allowed without
 * namespace flags; execve/execveat are needed for the in-flight fexecve and
 * app-host installs its own no-exec filter after startup. readlink/getsock*
 * are read-only introspection needed by interpreter and Go runtimes. One entry
 * expands to ALLOW_SYS(nr); the caller defines that macro.
 */
#define EDGE_SECCOMP_ALLOWLIST                                                           \
    ALLOW_SYS(__NR_read), ALLOW_SYS(__NR_write), ALLOW_SYS(__NR_readv),                  \
        ALLOW_SYS(__NR_writev), ALLOW_SYS(__NR_pread64), ALLOW_SYS(__NR_pwrite64),       \
        ALLOW_SYS(__NR_close), ALLOW_SYS(__NR_lseek), ALLOW_SYS(__NR_fstat),             \
        ALLOW_SYS(__NR_newfstatat), ALLOW_SYS(__NR_statx), ALLOW_SYS(__NR_faccessat),    \
        ALLOW_SYS(__NR_openat), ALLOW_SYS(__NR_getcwd), ALLOW_SYS(__NR_getdents64),      \
        ALLOW_SYS(__NR_ioctl), ALLOW_SYS(__NR_fcntl), ALLOW_SYS(__NR_dup),               \
        ALLOW_SYS(__NR_dup3), ALLOW_SYS(__NR_pipe2), ALLOW_SYS(__NR_mmap),               \
        ALLOW_SYS(__NR_mprotect), ALLOW_SYS(__NR_munmap), ALLOW_SYS(__NR_mremap),        \
        ALLOW_SYS(__NR_brk), ALLOW_SYS(__NR_madvise), ALLOW_SYS(__NR_mlock),             \
        ALLOW_SYS(__NR_munlock), ALLOW_SYS(__NR_membarrier),                             \
        ALLOW_SYS(__NR_memfd_create), ALLOW_SYS(__NR_fadvise64),                         \
        ALLOW_SYS(__NR_rt_sigaction), ALLOW_SYS(__NR_rt_sigprocmask),                    \
        ALLOW_SYS(__NR_rt_sigreturn), ALLOW_SYS(__NR_rt_sigtimedwait),                   \
        ALLOW_SYS(__NR_sigaltstack), ALLOW_SYS(__NR_set_robust_list),                    \
        ALLOW_SYS(__NR_get_robust_list), ALLOW_SYS(__NR_rseq),                           \
        ALLOW_SYS(__NR_set_tid_address), ALLOW_SYS(__NR_futex), ALLOW_SYS(__NR_sched_yield),\
        ALLOW_SYS(__NR_sched_getaffinity), ALLOW_SYS(__NR_execve), \
        ALLOW_SYS(__NR_execveat), ALLOW_SYS(__NR_clock_gettime),                         \
        ALLOW_SYS(__NR_clock_nanosleep), ALLOW_SYS(__NR_nanosleep),                      \
        ALLOW_SYS(__NR_gettimeofday), ALLOW_SYS(__NR_getrandom), ALLOW_SYS(__NR_uname),  \
        ALLOW_SYS(__NR_sysinfo), ALLOW_SYS(__NR_statfs), ALLOW_SYS(__NR_fstatfs),        \
        ALLOW_SYS(__NR_getpid), ALLOW_SYS(__NR_gettid), ALLOW_SYS(__NR_getuid),          \
        ALLOW_SYS(__NR_geteuid), ALLOW_SYS(__NR_getgid), ALLOW_SYS(__NR_getegid),        \
        ALLOW_SYS(__NR_getppid), ALLOW_SYS(__NR_tgkill), ALLOW_SYS(__NR_exit),           \
        ALLOW_SYS(__NR_exit_group), ALLOW_SYS(__NR_prlimit64), ALLOW_SYS(__NR_getrlimit),\
        ALLOW_SYS(__NR_epoll_create1), ALLOW_SYS(__NR_epoll_ctl),                        \
        ALLOW_SYS(__NR_epoll_pwait), ALLOW_SYS(__NR_eventfd2),                           \
        ALLOW_SYS(__NR_timerfd_create), ALLOW_SYS(__NR_timerfd_settime),                 \
        ALLOW_SYS(__NR_timerfd_gettime), ALLOW_SYS(__NR_ppoll), ALLOW_SYS(__NR_pselect6),\
        ALLOW_SYS(__NR_poll), ALLOW_SYS(__NR_sendto), ALLOW_SYS(__NR_recvfrom),          \
        ALLOW_SYS(__NR_sendmsg), ALLOW_SYS(__NR_recvmsg), ALLOW_SYS(__NR_arch_prctl), ALLOW_SYS(__NR_prctl),    \
        ALLOW_SYS(__NR_open), ALLOW_SYS(__NR_access), ALLOW_SYS(__NR_faccessat2),        \
        ALLOW_SYS(__NR_openat2), ALLOW_SYS(__NR_readlink), ALLOW_SYS(__NR_readlinkat),  \
        ALLOW_SYS(__NR_getsockname), ALLOW_SYS(__NR_getpeername), ALLOW_SYS(__NR_getsockopt), \
        ALLOW_SYS(__NR_shutdown), ALLOW_SYS(__NR_fsync), ALLOW_SYS(__NR_fdatasync),          \
        ALLOW_SYS(__NR_sync_file_range), ALLOW_SYS(__NR_ftruncate), ALLOW_SYS(__NR_fchmod),  \
        ALLOW_SYS(__NR_fchmodat), ALLOW_SYS(__NR_unlink), ALLOW_SYS(__NR_unlinkat),          \
        ALLOW_SYS(__NR_rename), ALLOW_SYS(__NR_renameat), ALLOW_SYS(__NR_renameat2),         \
        ALLOW_SYS(__NR_mkdir), ALLOW_SYS(__NR_mkdirat), ALLOW_SYS(__NR_rmdir)

#endif
