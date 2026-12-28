#include "edge_param_lock.h"

#include <math.h>
#include <string.h>

struct edge_param_lock_s {
    edge_param_desc_t *descs;
    size_t count;
    edge_param_unlock_port_t unlock_port;
    bool has_unlock_port;
    bool committed;
};

size_t edge_param_lock_storage_size(void) {
    return sizeof(edge_param_lock_t);
}

static bool desc_valid(const edge_param_desc_t *desc) {
    if (!desc->name || desc->name[0] == '\0') {
        return false;
    }
    if (!isfinite(desc->min) || !isfinite(desc->max) || desc->min > desc->max) {
        return false;
    }
    if (!isfinite(desc->increment) || desc->increment < 0.0) {
        return false;
    }
    return isfinite(desc->value) && desc->value >= desc->min && desc->value <= desc->max;
}

edge_param_lock_t *edge_param_lock_init_in(void *storage, size_t storage_size,
                                           edge_param_desc_t *descs, size_t count,
                                           const edge_param_unlock_port_t *unlock_port) {
    if (!storage || storage_size < sizeof(edge_param_lock_t) || !descs || count == 0u) {
        return NULL;
    }
    for (size_t i = 0; i < count; i++) {
        if (!desc_valid(&descs[i])) {
            return NULL;
        }
    }
    edge_param_lock_t *lock = (edge_param_lock_t *)storage;
    memset(lock, 0, sizeof(*lock));
    lock->descs = descs;
    lock->count = count;
    if (unlock_port && unlock_port->authorize_unlock) {
        lock->unlock_port = *unlock_port;
        lock->has_unlock_port = true;
    }
    return lock;
}

static edge_param_desc_t *find_desc(edge_param_lock_t *lock, const char *name) {
    for (size_t i = 0; i < lock->count; i++) {
        if (strcmp(lock->descs[i].name, name) == 0) {
            return &lock->descs[i];
        }
    }
    return NULL;
}

static bool increment_aligned(const edge_param_desc_t *desc, double value) {
    if (desc->increment == 0.0) {
        return true;
    }
    double steps = (value - desc->min) / desc->increment;
    double nearest = round(steps);
    /* Tolerance scales with magnitude so large setpoints with small steps
     * are not rejected for representation error alone. */
    return fabs(steps - nearest) <= 1e-9 * (1.0 + fabs(steps));
}

int edge_param_lock_set(edge_param_lock_t *lock, const char *name, double value,
                        bool *reboot_pending) {
    if (!lock || !name || !isfinite(value)) {
        return -1;
    }
    edge_param_desc_t *desc = find_desc(lock, name);
    if (!desc) {
        return -1;
    }
    if (lock->committed || desc->locked) {
        return -2;
    }
    if (value < desc->min || value > desc->max) {
        return -3;
    }
    if (!increment_aligned(desc, value)) {
        return -4;
    }
    desc->value = value;
    if (reboot_pending) {
        *reboot_pending = desc->reboot_required;
    }
    return 0;
}

int edge_param_lock_get(const edge_param_lock_t *lock, const char *name, double *out) {
    if (!lock || !name || !out) {
        return -1;
    }
    for (size_t i = 0; i < lock->count; i++) {
        if (strcmp(lock->descs[i].name, name) == 0) {
            *out = lock->descs[i].value;
            return 0;
        }
    }
    return -1;
}

int param_lock_commit(edge_param_lock_t *lock) {
    if (!lock) {
        return -1;
    }
    for (size_t i = 0; i < lock->count; i++) {
        lock->descs[i].locked = true;
    }
    lock->committed = true;
    return 0;
}

bool edge_param_lock_committed(const edge_param_lock_t *lock) {
    return lock && lock->committed;
}

int edge_param_lock_unlock(edge_param_lock_t *lock) {
    if (!lock) {
        return -1;
    }
    if (!lock->has_unlock_port || !lock->unlock_port.authorize_unlock(lock->unlock_port.ctx)) {
        return -2;
    }
    for (size_t i = 0; i < lock->count; i++) {
        lock->descs[i].locked = false;
    }
    lock->committed = false;
    return 0;
}
