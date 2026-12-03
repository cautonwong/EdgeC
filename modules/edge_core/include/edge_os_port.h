/**
 * @file edge_os_port.h
 * @brief EdgeOS Operating System Abstraction Layer (HAL)
 */

#ifndef EDGE_OS_PORT_H
#define EDGE_OS_PORT_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __ZEPHYR__

#include <zephyr/kernel.h>

/* --- Zephyr RTOS Abstraction --- */
#define EDGE_MALLOC(size)       k_malloc(size)
#define EDGE_CALLOC(n, size)    k_calloc(n, size)
#define EDGE_FREE(ptr)          k_free(ptr)

typedef struct k_mutex edge_mutex_t;
typedef struct k_thread edge_thread_t;

/* Zephyr Thread Wrapper */
int edge_mutex_init(edge_mutex_t *mutex);
int edge_mutex_lock(edge_mutex_t *mutex);
int edge_mutex_unlock(edge_mutex_t *mutex);
int edge_mutex_destroy(edge_mutex_t *mutex);

int edge_thread_create(edge_thread_t *thread, void (*entry)(void *), void *arg);
int edge_thread_join(edge_thread_t *thread);

#else

/* --- Linux / POSIX (pthreads) Abstraction --- */
#include <pthread.h>
#include <stdlib.h>

#define EDGE_MALLOC(size)       malloc(size)
#define EDGE_CALLOC(n, size)    calloc(n, size)
#define EDGE_FREE(ptr)          free(ptr)

typedef pthread_mutex_t edge_mutex_t;

/* The port entry returns void while pthread_create wants void *(*)(void *), so
 * the caller-allocated handle keeps its own trampoline instead of casting. */
typedef struct {
    pthread_t tid;
    void (*entry)(void *);
    void *arg;
} edge_thread_t;

static inline void *edge_thread_start(void *thread) {
    edge_thread_t *handle = thread;
    handle->entry(handle->arg);
    return NULL;
}

/* POSIX Thread Wrapper */
static inline int edge_mutex_init(edge_mutex_t *mutex) {
    return pthread_mutex_init(mutex, NULL) == 0 ? 0 : -1;
}

static inline int edge_mutex_lock(edge_mutex_t *mutex) {
    return pthread_mutex_lock(mutex) == 0 ? 0 : -1;
}

static inline int edge_mutex_unlock(edge_mutex_t *mutex) {
    return pthread_mutex_unlock(mutex) == 0 ? 0 : -1;
}

static inline int edge_mutex_destroy(edge_mutex_t *mutex) {
    return pthread_mutex_destroy(mutex) == 0 ? 0 : -1;
}

static inline int edge_thread_create(edge_thread_t *thread, void (*entry)(void *), void *arg) {
    thread->entry = entry;
    thread->arg = arg;
    return pthread_create(&thread->tid, NULL, edge_thread_start, thread) == 0 ? 0 : -1;
}

static inline int edge_thread_join(edge_thread_t *thread) {
    return pthread_join(thread->tid, NULL) == 0 ? 0 : -1;
}

#endif

#endif // EDGE_OS_PORT_H
