# targets/common/product_skeleton/CMakeLists.txt
# Isomorphic DCU/IEMS product skeleton (Stage 2, #645): boot/lifecycle
# mechanics, device_io opener, app-host backend halves, points-latest read.
# Anti-drift: skeleton only, no business logic; lift on second encounter only.
# Business rules belong in domain/, components/ or the product target.

add_library(edge_product_skeleton STATIC
    src/edge_app_host_backend.c
    src/edge_device_io.c
    src/edge_product_boot.c
)

target_include_directories(edge_product_skeleton PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(edge_product_skeleton PUBLIC
    edge_core
    edge_point_store
    edge_sqlite_adapters
    edge_app_host_runtime
    edge_linux_platform
    libuv::uv_a
)
target_link_libraries(edge_product_skeleton PRIVATE cjson SQLite::SQLite3)
