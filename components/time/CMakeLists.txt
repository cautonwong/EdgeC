# Time-sync quality state machine (PTP/IRIG-B > SNTP > IEC104 > holdover).
add_library(edge_time STATIC
    src/edge_time_sync.c
)
target_include_directories(edge_time PUBLIC include)
target_link_libraries(edge_time PUBLIC edge_common_interface)
