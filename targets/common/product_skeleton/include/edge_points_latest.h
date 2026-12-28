/**
 * @file edge_points_latest.h
 * @brief Management-plane latest-points JSON skeleton (DCU/IEMS).
 *
 * Anti-drift rule for targets/common (Stage 2, #645): common holds only the
 * isomorphic product skeleton that at least two products already carry;
 * business logic stays in domain/, components/ or the product target, and a
 * helper is lifted here only on its second encounter. Kept in its own header
 * so config/boot consumers do not transitively pull point_store types.
 */
#ifndef EDGE_POINTS_LATEST_H
#define EDGE_POINTS_LATEST_H

#include "point_store.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Latest-points JSON for a comma-separated handle list.
 * Returns a malloc'd string the caller frees, or NULL on bad input/OOM.
 */
char *edge_points_latest_json(point_store_t *store, const char *handles_csv);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_POINTS_LATEST_H */
