add_library(example STATIC example.c)
target_link_libraries(example PRIVATE libuv::uv_a)
