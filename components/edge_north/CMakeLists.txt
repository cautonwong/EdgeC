find_package(CURL REQUIRED)
# components/edge_north/CMakeLists.txt

add_library(edge_north STATIC
    src/northbound_mgr.c
    src/north_ipc.c
    src/north_protocol.c
    src/north_result_queue.c
    src/snf_manager.c
    src/snf_archive_backfill.c
    src/north_retry_budget.c
    src/edge_uns_engine.c
)

target_include_directories(edge_north PUBLIC
    ${CMAKE_SOURCE_DIR}/components/edge_session/include
    include
    ${CMAKE_SOURCE_DIR}/foundation/include
)

target_link_libraries(edge_north PUBLIC
    edge_codec
    edge_log
    edge_common_interface
    edge_foundation
)
target_link_libraries(edge_north PUBLIC edge_core)
target_link_libraries(edge_north PRIVATE libuv::uv_a cjson CURL::libcurl SQLite::SQLite3)
