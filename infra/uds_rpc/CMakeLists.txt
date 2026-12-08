add_library(edge_rest_api STATIC
    src/rest_server.c
    src/rest_latest_value.c
    src/rest_system.c
    src/rest_apps_package.c
    src/rest_apps_settings.c
    src/rest_uds_server.c
)

target_include_directories(edge_rest_api PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/foundation/include
)
target_include_directories(edge_rest_api PRIVATE ${CMAKE_SOURCE_DIR}/infra/platform/include)

target_link_libraries(edge_rest_api PUBLIC
    edge_core
    edge_io
    edge_api
    edge_log
)
target_link_libraries(edge_rest_api PRIVATE libuv::uv_a cjson edge_linux_platform)
