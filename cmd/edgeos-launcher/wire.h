#ifndef EDGEOS_LAUNCHER_WIRE_H
#define EDGEOS_LAUNCHER_WIRE_H

#include <stddef.h>
#include <stdint.h>

#include "edge_launcher_port.h"

/** Parse launch_spec_t + argv/env strings from one SCM_RIGHTS datagram. */
int launcher_parse_wire(const uint8_t *buf, size_t len, launch_spec_t *spec, char **args,
                        char **env);

#endif
