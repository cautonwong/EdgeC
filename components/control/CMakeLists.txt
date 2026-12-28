# SBO (Select-Before-Operate) state machine: monotonic expiry, audit, no globals.
add_library(edge_control STATIC
    src/edge_sbo.c
    src/edge_failsafe_lattice.c
)
target_include_directories(edge_control PUBLIC include)
target_link_libraries(edge_control PUBLIC edge_common_interface)
