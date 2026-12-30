add_library(example STATIC example.c)
target_link_libraries(example PUBLIC libuv::uv_a)
