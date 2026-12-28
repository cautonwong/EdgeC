#include <stdio.h>

#include "assembly.h"
#include "config_load.h"
#include "edge_product_boot.h"

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    return edge_product_boot_main(argc, argv, dcu_config_load, dcu_config_get, &g_dcu_config.file,
                                  "🚀 Starting EdgeC DCU (Series 6xxx) - Digital Twin Marathon",
                                  dcu_assembly_run);
}
