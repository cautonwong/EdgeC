# Pure distribution-terminal invariants: FTU/DTU aggregate and RT/MMS ports.
add_library(edge_domain_dist_terminal STATIC
    src/dist_terminal.c
)
target_include_directories(edge_domain_dist_terminal PUBLIC include)
target_link_libraries(edge_domain_dist_terminal PUBLIC edge_domain_common)
