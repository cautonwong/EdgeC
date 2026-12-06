# tests/suites/mcp.cmake (generated split of tests/CMakeLists.txt)


# AEP-506 工业 MCP Server 分发器与双轨传输层测试
add_executable(test_mcp_dispatcher test_mcp_dispatcher.c)
target_include_directories(test_mcp_dispatcher PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mcp/include
    ${CMAKE_SOURCE_DIR}/targets/common/assembly/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
)
target_link_libraries(test_mcp_dispatcher PRIVATE -Wl,--start-group edge_mcp
    edge_core
    edge_io
    edge_stream
    edge_infra
    cjson
    libuv::uv_a
    pthread dl rt m
    edge_bootstrap edge_linux_platform -Wl,--end-group)
add_test(NAME test_mcp_dispatcher COMMAND test_mcp_dispatcher)


add_executable(test_mcp_server_protocol test_mcp_server_protocol.c)
target_include_directories(test_mcp_server_protocol PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mcp/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
)
target_link_libraries(test_mcp_server_protocol PRIVATE -Wl,--start-group edge_mcp
    edge_core
    edge_io
    edge_stream
    edge_infra
    cjson
    libuv::uv_a
    pthread dl rt m edge_linux_platform -Wl,--end-group)
add_test(NAME test_mcp_server_protocol COMMAND test_mcp_server_protocol)


# AEP-510 工业共享 MCP 总线与多客户端 UDS 传输层单测
add_executable(test_mcp_uds test_mcp_uds.c)
target_include_directories(test_mcp_uds PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mcp/include
    ${CMAKE_SOURCE_DIR}/targets/common/assembly/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
)
target_link_libraries(test_mcp_uds PRIVATE -Wl,--start-group edge_mcp
    edge_mcp_industry
    edge_bootstrap
    edge_core
    edge_io
    edge_stream
    edge_infra
    cjson
    libuv::uv_a
    pthread dl rt m edge_linux_platform -Wl,--end-group)
add_test(NAME test_mcp_uds COMMAND test_mcp_uds)


# AEP-508 行业专有算法 MCP 工具链单测
add_executable(test_mcp_industry_tools test_mcp_industry_tools.c)
target_include_directories(test_mcp_industry_tools PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mcp/include
    ${CMAKE_SOURCE_DIR}/targets/common/assembly/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
)
target_link_libraries(test_mcp_industry_tools PRIVATE -Wl,--start-group edge_mcp
    edge_mcp_industry
    edge_bootstrap
    edge_core
    edge_io
    edge_stream
    edge_infra
    cjson
    libuv::uv_a
    cmocka::cmocka
    pthread dl rt m edge_linux_platform -Wl,--end-group)
add_test(NAME test_mcp_industry_tools COMMAND test_mcp_industry_tools)


# ARCH-MCP-02 工业级共享 MCP 神经总线与安全门禁单测
add_executable(test_mcp_bus_security test_mcp_bus_security.c)
target_include_directories(test_mcp_bus_security PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mcp/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
)
target_link_libraries(test_mcp_bus_security PRIVATE -Wl,--start-group edge_mcp
    edge_core
    edge_io
    edge_stream
    edge_infra
    cjson
    libuv::uv_a
    cmocka::cmocka
    pthread dl rt m edge_linux_platform -Wl,--end-group)
add_test(NAME test_mcp_bus_security COMMAND test_mcp_bus_security)


# ARCH-MCP-03 微服务 Provider 动态挂载与工业原子工具集成单测
add_executable(test_mcp_microservices_integration test_mcp_microservices_integration.c)
target_include_directories(test_mcp_microservices_integration PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mcp/include
    ${CMAKE_SOURCE_DIR}/targets/common/assembly/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
)
target_link_libraries(test_mcp_microservices_integration PRIVATE -Wl,--start-group edge_mcp
    edge_mcp_industry
    edge_bootstrap
    edge_core
    edge_io
    edge_stream
    edge_infra
    cjson
    libuv::uv_a
    cmocka::cmocka
    pthread dl rt m edge_linux_platform -Wl,--end-group)
add_test(NAME test_mcp_microservices_integration COMMAND test_mcp_microservices_integration)
