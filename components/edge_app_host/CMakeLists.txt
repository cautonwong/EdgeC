# Host ABI server (runs inside the sandboxed app-host process).
add_library(edge_app_host STATIC
    src/app_host_server.c
    src/app_host_server_actions.c
    src/app_host_v2.c
    src/app_host_quarantine.c
    src/app_host_schedule.c
    src/app_host_server_schedule.c
)

target_include_directories(edge_app_host PUBLIC
    include
)

# app_task.h defines the schedule task-id contract used by app_host_schedule.h.
target_include_directories(edge_app_host PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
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
    src/app_host_mcp.c
    src/app_point_shm.c
)

target_include_directories(edge_app_host_runtime PUBLIC
    include
    # The shm layout contract is shared with the app SDK (sdk/c), one definition.
    ${CMAKE_SOURCE_DIR}/sdk/c
    ${CMAKE_SOURCE_DIR}/components/data_plane/point_store/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/domain/app_governance/include
)

target_link_libraries(edge_app_host_runtime PUBLIC
    edge_app_host
    edge_point_store
    edge_domain_app_governance
    edge_mcp
)
target_link_libraries(edge_app_host_runtime PRIVATE libuv::uv_a edge_common_interface)
