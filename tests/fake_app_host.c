/**
 * @file fake_app_host.c
 * @brief Child for runtime stop tests: holds the inherited ABI fd, never acks.
 */

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_close_fd = 0;

static void _on_usr1(int sig) {
    (void)sig;
    g_close_fd = 1;
}

int main(int argc, char **argv) {
    int abi_fd = 3;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--fd") == 0) abi_fd = atoi(argv[i + 1]);
    }
    /* The destroy deadline test needs a child that outlives SIGTERM. */
    if (getenv("EDGEC_FAKE_IGNORE_SIGTERM")) signal(SIGTERM, SIG_IGN);
    int close_on_usr1 = getenv("EDGEC_FAKE_CLOSE_ON_USR1") != NULL;
    if (close_on_usr1) signal(SIGUSR1, _on_usr1);
    for (;;) {
        pause();
        if (close_on_usr1 && g_close_fd) {
            g_close_fd = 0;
            close(abi_fd);
        }
    }
}
