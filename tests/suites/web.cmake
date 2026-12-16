# tests/suites/web.cmake (generated split of tests/CMakeLists.txt)

# AEP-490 EdgeOS Web 设计系统 Tokens 与深黑主题测试
add_executable(test_web_design_tokens test_web_design_tokens.c)
target_link_libraries(test_web_design_tokens PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_design_tokens COMMAND test_web_design_tokens
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-493 DataCurves ECharts 工业级负荷曲线与 LTTB 动态降采样及十字准星测试
add_executable(test_web_data_curves test_web_data_curves.c)
target_link_libraries(test_web_data_curves PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_data_curves COMMAND test_web_data_curves
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-494 IEMS Sankey 动态能流图与 TOU 分时套利看板测试
add_executable(test_web_iems_energy_flow test_web_iems_energy_flow.c)
target_link_libraries(test_web_iems_energy_flow PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_iems_energy_flow COMMAND test_web_iems_energy_flow
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-498 Web ANSI 实时日志流控制台与过滤导出终端测试
add_executable(test_web_log_terminal test_web_log_terminal.c)
target_include_directories(test_web_log_terminal PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
)
target_link_libraries(test_web_log_terminal PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_log_terminal COMMAND test_web_log_terminal
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-499 全景实时系统级 Metrics 矩阵与 DataHub/DDS 资源监控看板测试
add_executable(test_web_metrics_matrix test_web_metrics_matrix.c)
target_include_directories(test_web_metrics_matrix PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
)
target_link_libraries(test_web_metrics_matrix PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_metrics_matrix COMMAND test_web_metrics_matrix
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-500 南向物理通道通信拓扑与 HPLC/无线信噪比热力图交互看板测试
add_executable(test_web_channel_topology test_web_channel_topology.c)
target_include_directories(test_web_channel_topology PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
)
target_link_libraries(test_web_channel_topology PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_channel_topology COMMAND test_web_channel_topology
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# Edge app store page, catalog, and permission registration
add_executable(test_web_app_store test_web_app_store.c)
target_link_libraries(test_web_app_store PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_app_store COMMAND test_web_app_store
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-501 全局抽屉式 Web 交互控制台与快捷按键召唤底座测试
add_executable(test_web_console_drawer test_web_console_drawer.c)
target_include_directories(test_web_console_drawer PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
)
target_link_libraries(test_web_console_drawer PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_console_drawer COMMAND test_web_console_drawer
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-502 交互式 CLI Shell 引擎与 WebSocket 双向协议通道测试
add_executable(test_web_cli_bridge test_web_cli_bridge.c)
target_include_directories(test_web_cli_bridge PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
)
target_link_libraries(test_web_cli_bridge PRIVATE
    edge_mgmt
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_cli_bridge COMMAND test_web_cli_bridge
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-503 工业协议原始报文抓包与实时十六进制解析器测试
add_executable(test_web_protocol_sniffer test_web_protocol_sniffer.c)
target_include_directories(test_web_protocol_sniffer PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
)
target_link_libraries(test_web_protocol_sniffer PRIVATE
    edge_mgmt
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_protocol_sniffer COMMAND test_web_protocol_sniffer
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-504 工业控制台安全门禁、高危操作双人复核与全量审计留痕测试
add_executable(test_web_console_rbac_audit test_web_console_rbac_audit.c)
target_include_directories(test_web_console_rbac_audit PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
)
target_link_libraries(test_web_console_rbac_audit PRIVATE
    edge_mgmt
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_console_rbac_audit COMMAND test_web_console_rbac_audit
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-507 工业 AI 伴侣抽屉与 MCP 工具调用组件测试
add_executable(test_web_ai_copilot test_web_ai_copilot.c)
target_link_libraries(test_web_ai_copilot PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_ai_copilot COMMAND test_web_ai_copilot
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

target_compile_definitions(test_web_design_tokens PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_data_curves PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_iems_energy_flow PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_log_terminal PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_metrics_matrix PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_channel_topology PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_app_store PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_console_drawer PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_cli_bridge PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_protocol_sniffer PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_console_rbac_audit PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_ai_copilot PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
