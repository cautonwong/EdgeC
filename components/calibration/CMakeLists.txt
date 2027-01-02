# Calibration pipeline: caller-allocated per-point state, polynomial clamp,
# deadband, hysteresis alarms with debounce. Pure C, no heap, no globals.
add_library(edge_calibration STATIC
    src/edge_calibration.c
)
target_include_directories(edge_calibration PUBLIC include)
target_link_libraries(edge_calibration PUBLIC edge_common_interface PRIVATE m)
