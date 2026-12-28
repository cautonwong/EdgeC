# Versioned setting-group atomic switch with an immutable audit trail.
add_library(edge_paramset STATIC
    src/edge_paramset.c
    src/edge_param_lock.c
)
target_include_directories(edge_paramset PUBLIC include)
target_link_libraries(edge_paramset PUBLIC edge_common_interface)
target_link_libraries(edge_paramset PRIVATE m)
