# Unified acquisition scheduler: caller-allocated task table, monotonic deadlines.
add_library(edge_acq STATIC
    src/edge_acq.c
)
target_include_directories(edge_acq PUBLIC include)
target_link_libraries(edge_acq PUBLIC edge_common_interface)
