add_library(edge_runtime STATIC
    src/algorithm_sum.c
    src/peak_shaving.c
)

target_include_directories(edge_runtime PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/foundation/include
)
target_link_libraries(edge_runtime PUBLIC edge_math edge_foundation)
target_link_libraries(edge_runtime PRIVATE libuv::uv_a)
