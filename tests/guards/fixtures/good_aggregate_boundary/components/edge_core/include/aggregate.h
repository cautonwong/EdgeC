#ifndef GOOD_AGGREGATE_H
#define GOOD_AGGREGATE_H

/* Opaque handle: the layout is not published, so no aggregate root leaks. */
typedef struct fixture_handle fixture_handle_t;
int fixture_handle_create(fixture_handle_t **out);

#endif
