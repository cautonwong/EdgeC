add_library(edge_point_store STATIC
    src/point_store.c
    src/acl_resolver.c
)

target_include_directories(edge_point_store PUBLIC
    include
)

target_link_libraries(edge_point_store PUBLIC
    edge_common_interface
)
target_link_libraries(edge_point_store PUBLIC edge_domain_common)
