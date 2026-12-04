# Domain libs are pure C11: standard library only, no libuv/SQLite/zlog/infra.
add_library(edge_domain_common STATIC src/domain_common.c)
target_include_directories(edge_domain_common PUBLIC include)
