# targets/common/assembly/CMakeLists.txt
# EdgeOS Single Composition Root & Application Bootstrap Layer

add_library(edge_bootstrap STATIC
    src/edge_composition_root.c
    src/edge_driver_runtime.c
)

target_include_directories(edge_bootstrap PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/edge_mcp/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/components/edge_north/include
    ${CMAKE_SOURCE_DIR}/infra/drivers/io_drivers/include
    ${CMAKE_SOURCE_DIR}/foundation/include
)

target_link_libraries(edge_bootstrap PUBLIC
    edge_common_interface
    edge_datahub_bridges
    edge_sqlite_adapters
    edge_port_adapters
    edge_core
    edge_infra
    edge_stream
    edge_north
    edge_infra_security
    edge_io_drivers
)
