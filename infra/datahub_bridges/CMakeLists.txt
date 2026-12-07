add_library(edge_datahub_bridges STATIC
    src/datahub_write_bridge.c
    src/datahub_read_bridge.c
    src/datahub_subscribe_bridge.c
)

target_include_directories(edge_datahub_bridges PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/point_store/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/edge_north/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/foundation/include
)

target_link_libraries(edge_datahub_bridges PUBLIC
    edge_core
    edge_point_store
    edge_stream
    edge_io
    edge_mcp
    edge_north
    edge_log
    edge_common_interface
)
target_link_libraries(edge_datahub_bridges PRIVATE libuv::uv_a)
