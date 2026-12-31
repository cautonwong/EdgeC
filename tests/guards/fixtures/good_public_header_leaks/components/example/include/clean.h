#ifndef GOOD_PUBLIC_HEADER_LEAKS_H
#define GOOD_PUBLIC_HEADER_LEAKS_H

/* Opaque forward declarations are the only legal way for a pointer to cross
 * a public header; implementation headers stay private. */
typedef struct sqlite3 sqlite3;
typedef struct cJSON cJSON;
typedef struct shm_ring_s shm_ring_t;

int clean_take(sqlite3 *db, cJSON *json, shm_ring_t *ring);

#endif
