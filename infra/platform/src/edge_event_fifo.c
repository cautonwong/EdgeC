/**
 * @file edge_event_fifo.c
 * @brief POSIX implementation of the shmring event FIFO port.
 */

#include "edge_event_fifo.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int edge_event_fifo_open(const char *name) {
    char fifo_path[384];
    int n = snprintf(fifo_path, sizeof(fifo_path), "/tmp/edgeos_ev_%s",
                     name ? name : "default");

    if (n <= 0 || n >= (int)sizeof(fifo_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    unlink(fifo_path);
    if (mkfifo(fifo_path, 0666) != 0) {
        return -1;
    }
    /* O_RDWR avoids ENXIO from O_WRONLY|O_NONBLOCK when no reader exists yet. */
    int fd = open(fifo_path, O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        int saved = errno;
        unlink(fifo_path);
        errno = saved;
    }
    return fd;
}
