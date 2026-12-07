# Versioned setting-group atomic switch with an immutable audit trail.
add_library(edge_paramset STATIC
    src/edge_paramset.c
)
target_include_directories(edge_paramset PUBLIC include)
target_link_libraries(edge_paramset PUBLIC edge_common_interface)
