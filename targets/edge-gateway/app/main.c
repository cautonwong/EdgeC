#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "assembly.h"
#include "config_load.h"

int main(int argc, char **argv) {
    /* Acceptance reads state lines from a pipe: stdout must be line buffered. */
    setvbuf(stdout, NULL, _IOLBF, 0);
    edge_gateway_config_t config;
    if (gateway_config_load(&config) != 0) {
        printf("[EDGE-GATEWAY-ERROR] invalid environment\n");
        return 2;
    }
    bool selftest = config.selftest || (argc > 1 && strcmp(argv[1], "--selftest") == 0);
    return gateway_assembly_run(selftest);
}
