# A/B upgrade decision logic: verify, trial boot, watchdog rollback.
add_library(edge_ota_state STATIC
    src/edge_ota_state.c
)
target_include_directories(edge_ota_state PUBLIC include)
target_link_libraries(edge_ota_state PUBLIC edge_common_interface)
