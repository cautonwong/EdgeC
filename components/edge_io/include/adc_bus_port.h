#ifndef ADC_BUS_PORT_H
#define ADC_BUS_PORT_H

#include <stddef.h>
#include <stdint.h>

#include "pipe_msg.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    int (*publish)(void *ctx, const pipe_msg_t *msg);
    int (*register_ref)(void *ctx, uint32_t tag_id, int fd, size_t len);
    /**
     * In-process sample handoff for products that consume ADC blocks directly
     * (e.g. RMS in the DSP). The driver owns the buffer for the duration of
     * the call; no fd or raw pointer crosses the stream ring. Returns 0 when
     * the block was consumed, negative to fall back to the ref path.
     */
    int (*samples)(void *ctx, uint32_t tag_id, const float *data, size_t count);
} adc_bus_port_t;

static inline int adc_bus_publish(const adc_bus_port_t *bus, const pipe_msg_t *msg) {
    return (bus && bus->publish) ? bus->publish(bus->ctx, msg) : -1;
}

static inline int adc_bus_register_ref(const adc_bus_port_t *bus, uint32_t tag_id, int fd,
                                       size_t len) {
    return (bus && bus->register_ref) ? bus->register_ref(bus->ctx, tag_id, fd, len) : -1;
}

static inline int adc_bus_samples(const adc_bus_port_t *bus, uint32_t tag_id, const float *data,
                                  size_t count) {
    return (bus && bus->samples) ? bus->samples(bus->ctx, tag_id, data, count) : -1;
}

#ifdef __cplusplus
}
#endif

#endif /* ADC_BUS_PORT_H */
