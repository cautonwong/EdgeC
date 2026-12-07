# Bounded monotonic-seq SOE ring with a consumer-owned persistence port.
add_library(edge_event STATIC
    src/edge_event_ring.c
)
target_include_directories(edge_event PUBLIC include)
target_link_libraries(edge_event PUBLIC edge_common_interface)
