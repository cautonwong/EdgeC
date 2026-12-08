cmake_minimum_required(VERSION 3.16)
project(edge_mcp C)

set(EDGE_MCP_SOURCES
    src/edge_mcp_dispatcher.c
    src/edge_mcp_bus.c
    src/transport/mcp_stdio.c
    src/transport/mcp_ws.c
    src/transport/mcp_uds.c
)

add_library(edge_mcp STATIC ${EDGE_MCP_SOURCES})

target_include_directories(edge_mcp PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_include_directories(edge_mcp PRIVATE ${CMAKE_SOURCE_DIR}/infra/platform/include)

target_link_libraries(edge_mcp PUBLIC
    cjson
    pthread dl rt m
)
target_link_libraries(edge_mcp PRIVATE libuv::uv_a edge_linux_platform)
