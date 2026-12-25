add_library(edge_app_platform_common STATIC
    src/edge_app_platform_common.c
    src/edge_app_platform_apps_json.c
    src/edge_app_platform_lifecycle.c
)
target_include_directories(edge_app_platform_common PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(edge_app_platform_common PUBLIC
    cjson
    edge_mgmt
    edge_infra
    edge_sqlite_adapters
    edge_app_host_runtime
    edge_linux_platform
)
