# Multi-client IEC 104 TCP session transport (listener + accept, backend-owned sessions).
add_library(edge_iec104_transport STATIC
    src/iec104_transport.c
)
target_include_directories(edge_iec104_transport PUBLIC include)
# libuv is an implementation detail of this module; the public header keeps it
# forward-declared only (check_public_uv_boundary).
target_link_libraries(edge_iec104_transport PUBLIC edge_log)
target_link_libraries(edge_iec104_transport PRIVATE libuv::uv_a)
