/**
 * @file main.c
 * @brief IEMS Commercial Energy Storage Gateway Entrypoint (Composition Root)
 */

#include <stdio.h>

#include "assembly.h"
#include "config_load.h"
#include "edge_product_boot.h"

int main(int argc, char *argv[]) {
    /* stdout 接管道时默认块缓冲:整行写完即刷。 */
    setvbuf(stdout, NULL, _IOLBF, 0);
    return edge_product_boot_main(argc, argv, iems_target_config_load, iems_config_get,
                                  &g_iems_config.file, NULL, iems_assembly_run);
}
