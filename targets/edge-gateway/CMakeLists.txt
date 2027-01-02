# Generic Edge Gateway composition root: selection, assembly and self-test only.
add_executable(edge-gateway
    app/main.c
    app/assembly.c
    app/config_load.c
)

target_include_directories(edge-gateway PRIVATE app)

target_link_libraries(edge-gateway PRIVATE
    edge_io
    edge_north
    edge_calibration
    edge_common_interface
    m
)

set_target_properties(edge-gateway PROPERTIES
    OUTPUT_NAME edge-gateway
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/products/edge-gateway/bin"
)
