/**
 * @file fake_app_host.c
 * @brief Child for runtime stop tests: holds the inherited ABI fd, never acks.
 */

#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

int main(void) {
    /* The destroy deadline test needs a child that outlives SIGTERM. */
    if (getenv("EDGEC_FAKE_IGNORE_SIGTERM")) signal(SIGTERM, SIG_IGN);
    for (;;) pause();
}
