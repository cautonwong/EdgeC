# components/edge_io/CMakeLists.txt

file(GLOB ENGINE_SOURCES src/engines/*.c)
file(GLOB REQUEST_SOURCES src/requests/*.c)

set(IO_SOURCES
    src/bus_orchestrator.c
    src/passthrough_mgr.c
    src/protocol_bridge.c
    src/ws_proto.c
    src/multibus_bridge.c
    src/protocol_converter.c
    ${ENGINE_SOURCES}
    ${REQUEST_SOURCES}
    # 服务层与调度层代码
    src/sched_engine.c
    src/sched_port.c
)

add_library(edge_io STATIC
    ${IO_SOURCES}
)

target_include_directories(edge_io PUBLIC include src/requests)
target_include_directories(edge_io PRIVATE src src/engines)

# edge_io owns no process-wide state: callers allocate orchestrators, engines,
# guards and storage and inject them from the composition root through
# edge_common_interface ports. edge_io includes no infra header and links only
# the libraries whose symbols it actually references.
target_link_libraries(edge_io PUBLIC edge_core edge_codec edge_session edge_common_interface)
target_link_libraries(edge_io PRIVATE libuv::uv_a open62541::open62541 m)


