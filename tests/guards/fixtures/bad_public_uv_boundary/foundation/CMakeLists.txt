add_library(bad_foundation STATIC bad.c)
target_link_libraries(bad_foundation PUBLIC libuv::uv_a)
target_link_libraries(bad_foundation PRIVATE zlog::zlog)
