# Host ABI server (runs inside the sandboxed app-host process).
add_library(edge_app_host STATIC
    src/app_host_server.c
)

target_include_directories(edge_app_host PUBLIC
    include
)

# edge_common_interface carries the sanitizer interface flags; linking it is
# what makes this component instrumented under ENABLE_ASAN/UBSAN builds.
target_link_libraries(edge_app_host PRIVATE libuv::uv_a cjson edge_common_interface)

# Product-side runtime: per-app app-host supervision + shared Host ABI ports.
# Kept separate so the sandboxed app-host binary does not link the launcher
# client, SQLite-facing adapters or product data planes.
add_library(edge_app_host_runtime STATIC
    src/app_host_runtime.c
    src/app_host_product_ports.c
)

target_include_directories(edge_app_host_runtime PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/components/data_plane/point_store/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/domain/app_governance/include
    ${CMAKE_SOURCE_DIR}/infra/platform/include
)

target_link_libraries(edge_app_host_runtime PUBLIC
    edge_app_host
    edge_point_store
    edge_domain_app_governance
    edge_linux_platform
)
target_link_libraries(edge_app_host_runtime PRIVATE libuv::uv_a edge_common_interface)
