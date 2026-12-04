# Pure DCU grid invariants: topology/line-loss, outage and load control.
add_library(edge_domain_dcu_grid STATIC
    src/dcu_relay_control.c
    src/dcu_topology_lineloss.c
    src/dcu_outage_detector.c
    src/dcu_load_control.c
    src/dcu_power_quality.c
)
target_include_directories(edge_domain_dcu_grid PUBLIC include ${CMAKE_SOURCE_DIR}/foundation/include)
target_link_libraries(edge_domain_dcu_grid PUBLIC edge_domain_common)
target_link_libraries(edge_domain_dcu_grid PRIVATE m)
