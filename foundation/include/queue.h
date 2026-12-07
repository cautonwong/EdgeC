/* Copyright (c) 2013, Ben Noordhuis <info@bnoordhuis.nl>
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#ifndef QUEUE_H_
#define QUEUE_H_

#include <stddef.h>

struct edge_queue {
    struct edge_queue* next;
    struct edge_queue* prev;
};

#define edge_queue_data(pointer, type, field) ((type*)((char*)(pointer)-offsetof(type, field)))

#define edge_queue_foreach(q, h) for ((q) = (h)->next; (q) != (h); (q) = (q)->next)

static inline void edge_queue_init(struct edge_queue* q) {
    q->next = q;
    q->prev = q;
}

static inline int edge_queue_empty(const struct edge_queue* q) {
    return q == q->next;
}

static inline struct edge_queue* edge_queue_head(const struct edge_queue* q) {
    return q->next;
}

static inline struct edge_queue* edge_queue_next(const struct edge_queue* q) {
    return q->next;
}

static inline void edge_queue_add(struct edge_queue* h, struct edge_queue* n) {
    h->prev->next = n->next;
    n->next->prev = h->prev;
    h->prev = n->prev;
    h->prev->next = h;
}

static inline void edge_queue_split(struct edge_queue* h, struct edge_queue* q, struct edge_queue* n) {
    n->prev = h->prev;
    n->prev->next = n;
    n->next = q;
    h->prev = q->prev;
    h->prev->next = h;
    q->prev = n;
}

static inline void edge_queue_move(struct edge_queue* h, struct edge_queue* n) {
    if (edge_queue_empty(h))
        edge_queue_init(n);
    else
        edge_queue_split(h, h->next, n);
}

static inline void edge_queue_insert_head(struct edge_queue* h, struct edge_queue* q) {
    q->next = h->next;
    q->prev = h;
    q->next->prev = q;
    h->next = q;
}

static inline void edge_queue_insert_tail(struct edge_queue* h, struct edge_queue* q) {
    q->next = h;
    q->prev = h->prev;
    q->prev->next = q;
    h->prev = q;
}

static inline void edge_queue_remove(struct edge_queue* q) {
    q->prev->next = q->next;
    q->next->prev = q->prev;
}

#endif /* QUEUE_H_ */
