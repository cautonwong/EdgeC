# Power-loss-safe circular freeze/event store over a consumer block port.
add_library(edge_wal_ring STATIC
    src/edge_wal_ring.c
)
target_include_directories(edge_wal_ring PUBLIC include)
target_link_libraries(edge_wal_ring PUBLIC edge_common_interface)
