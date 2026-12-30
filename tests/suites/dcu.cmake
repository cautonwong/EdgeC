# tests/suites/dcu.cmake (generated split of tests/CMakeLists.txt)

add_edge_test(test_dcu_inventory test_dcu_inventory.c)

add_edge_test(test_dcu_shadow_capacity test_dcu_shadow_capacity.c)
target_include_directories(test_dcu_shadow_capacity PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")

add_edge_test(test_dcu_polling_loop test_dcu_polling_loop.c)

add_edge_test(test_dcu_storage test_dcu_storage.c)

add_edge_test(test_dcu_integration test_dcu_integration.c)

add_edge_test(test_dcu_router test_dcu_router.c)

add_edge_test(test_dcu_north_source test_dcu_north_source.c)

add_edge_test(test_dcu_app_platform test_dcu_app_platform.c)
target_link_libraries(test_dcu_app_platform PRIVATE crypto_backend_test_support)
target_include_directories(test_dcu_app_platform PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")

add_edge_test(test_dcu_app_host_v2_ports test_dcu_app_host_v2_ports.c)
target_include_directories(test_dcu_app_host_v2_ports PRIVATE
                           "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_app_host_v2_ports PRIVATE crypto_backend_test_support
                      edge_sqlite_adapters SQLite::SQLite3)

add_edge_test(test_dcu_advanced_modules test_dcu_advanced_modules.c)

add_edge_test(test_dcu_698_outage_bridge test_dcu_698_outage_bridge.c)
target_include_directories(test_dcu_698_outage_bridge PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_outage_bridge PRIVATE dcu_app_lib edge_infra)


add_edge_test(test_dcu_business_engines test_dcu_business_engines.c)
target_include_directories(test_dcu_business_engines PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_business_engines PRIVATE dcu_app_lib edge_infra)


add_edge_test(test_dcu_698_devmgr test_dcu_698_devmgr.c)
target_include_directories(test_dcu_698_devmgr PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_devmgr PRIVATE dcu_app_lib edge_infra edge_codec)


add_edge_test(test_dcu_698_file test_dcu_698_file.c)
target_include_directories(test_dcu_698_file PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_file PRIVATE dcu_app_lib edge_infra edge_codec)


add_edge_test(test_dcu_phase1_delivery test_dcu_phase1_delivery.c)
target_link_libraries(test_dcu_phase1_delivery PRIVATE dcu_app_lib edge_infra edge_infra_security)


add_edge_test(test_dcu_node test_dcu_node.c)
target_include_directories(test_dcu_node PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app" "${CMAKE_SOURCE_DIR}/targets/common/assembly/include")
target_link_libraries(test_dcu_node PRIVATE dcu_app_lib edge_bootstrap)


add_edge_test(test_dcu_node_pipeline test_dcu_node_pipeline.c)
target_include_directories(test_dcu_node_pipeline PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app" "${CMAKE_SOURCE_DIR}/targets/common/assembly/include")
target_link_libraries(test_dcu_node_pipeline PRIVATE dcu_app_lib edge_bootstrap)


# D-18：控制命令走驱动并校验 9C/DC 应答；raw_io 不得出现在控制路径。
add_edge_test(test_dcu_control_path test_dcu_control_path.c)
target_include_directories(test_dcu_control_path PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_control_path PRIVATE dcu_app_lib edge_bootstrap)
target_link_options(test_dcu_control_path PRIVATE -Wl,--wrap=edge_api_raw_io
                                                    -Wl,--wrap=edge_api_raw_io_ex)


add_edge_test(test_dcu_runtime_health test_dcu_runtime_health.c)

if(ENABLE_TSAN)
    # 只有同时打开 storage 与档案库的用例会触发 SQLite 内部 open/close 相反的
    # 锁序；抑制文件只挂在这些用例上，其他用例保持无抑制。
    foreach(tsan_sqlite_test test_dcu_node test_dcu_node_pipeline test_dcu_control_path
            test_dcu_runtime_health test_dcu_storage)
        set_tests_properties(${tsan_sqlite_test} PROPERTIES ENVIRONMENT
            "TSAN_OPTIONS=halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
    endforeach()
endif()
target_include_directories(test_dcu_runtime_health PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_runtime_health PRIVATE dcu_app_lib)

# 同一 build dir 并发跑两次：固定 /tmp 状态路径会互相踩，进程内唯一路径不会。
add_test(NAME test_dcu_runtime_health_concurrent
         COMMAND ${CMAKE_SOURCE_DIR}/ci/scripts/run_concurrent_binary.sh
                 $<TARGET_FILE:test_dcu_runtime_health>)
set_tests_properties(test_dcu_runtime_health_concurrent PROPERTIES TIMEOUT 180)
if(ENABLE_ASAN)
    set_tests_properties(test_dcu_runtime_health_concurrent PROPERTIES
        ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1")
endif()
if(ENABLE_TSAN)
    set_tests_properties(test_dcu_runtime_health_concurrent PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
endif()


add_edge_test(test_dcu_698_object_model test_dcu_698_object_model.c)
target_include_directories(test_dcu_698_object_model PRIVATE
    "${CMAKE_SOURCE_DIR}/targets/dcu/app"
    "${CMAKE_SOURCE_DIR}/tests/fixtures")
target_link_libraries(test_dcu_698_object_model PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_archive test_dcu_698_archive.c)
target_include_directories(test_dcu_698_archive PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_archive PRIVATE dcu_app_lib)
# D-62：捕获 edge_api 交给 645 驱动的地址表，证明档案删除后帧地址随下标刷新。
target_link_options(test_dcu_698_archive PRIVATE -Wl,--wrap=edge_api_set_protocol_meta)


add_edge_test(test_dcu_698_catalog test_dcu_698_catalog.c)
target_include_directories(test_dcu_698_catalog PRIVATE
    "${CMAKE_SOURCE_DIR}/targets/dcu/app"
    "${CMAKE_SOURCE_DIR}/tests/fixtures")
target_link_libraries(test_dcu_698_catalog PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_var test_dcu_698_var.c)
target_include_directories(test_dcu_698_var PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_var PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_report test_dcu_698_report.c)
target_include_directories(test_dcu_698_report PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_report PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_axdr test_dcu_698_axdr.c)
target_include_directories(test_dcu_698_axdr PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_axdr PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_harmonic test_dcu_698_harmonic.c)
target_include_directories(test_dcu_698_harmonic PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_harmonic PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_wire_vectors test_dcu_698_wire_vectors.c)
target_include_directories(test_dcu_698_wire_vectors PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_wire_vectors PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_param test_dcu_698_param.c)
target_include_directories(test_dcu_698_param PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_param PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_record test_dcu_698_record.c)
target_include_directories(test_dcu_698_record PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_record PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_value_table test_dcu_698_value_table.c)
target_include_directories(test_dcu_698_value_table PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_value_table PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_class22 test_dcu_698_class22.c)
target_include_directories(test_dcu_698_class22 PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_class22 PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_tasks test_dcu_698_tasks.c)
target_include_directories(test_dcu_698_tasks PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_tasks PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_schemes test_dcu_698_schemes.c)
target_include_directories(test_dcu_698_schemes PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_schemes PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_scheme_mgmt test_dcu_698_scheme_mgmt.c)
target_include_directories(test_dcu_698_scheme_mgmt PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_include_directories(test_dcu_698_scheme_mgmt PRIVATE "${CMAKE_SOURCE_DIR}/tests/fixtures")
target_link_libraries(test_dcu_698_scheme_mgmt PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_rules test_dcu_698_rules.c)
target_include_directories(test_dcu_698_rules PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_rules PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_freeze test_dcu_698_freeze.c)
target_include_directories(test_dcu_698_freeze PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_freeze PRIVATE dcu_app_lib)

add_edge_test(test_dcu_698_stat test_dcu_698_stat.c)
target_include_directories(test_dcu_698_stat PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_stat PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_demand test_dcu_698_demand.c)
target_include_directories(test_dcu_698_demand PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_demand PRIVATE dcu_app_lib)

add_edge_test(test_dcu_698_group test_dcu_698_group.c)
target_include_directories(test_dcu_698_group PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_group PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_comm test_dcu_698_comm.c)
target_include_directories(test_dcu_698_comm PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_comm PRIVATE dcu_app_lib)

add_edge_test(test_dcu_runtime_self_exit test_dcu_runtime_self_exit.c)
target_include_directories(test_dcu_runtime_self_exit PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_runtime_self_exit PRIVATE dcu_app_lib)

add_edge_test(test_dcu_heartbeat_stop test_dcu_heartbeat_stop.c)
target_include_directories(test_dcu_heartbeat_stop PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_heartbeat_stop PRIVATE dcu_app_lib)

add_edge_test(test_driver_dlt698 test_driver_dlt698.c)
target_include_directories(test_driver_dlt698 PRIVATE ${CMAKE_SOURCE_DIR}/components/edge_io/src)
target_include_directories(test_driver_dlt698 PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_include_directories(test_driver_dlt698 PRIVATE "${CMAKE_SOURCE_DIR}/tests/fixtures")
target_link_libraries(test_driver_dlt698 PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_appconn test_dcu_698_appconn.c)
target_include_directories(test_dcu_698_appconn PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_include_directories(test_dcu_698_appconn PRIVATE "${CMAKE_SOURCE_DIR}/tests/fixtures")
target_link_libraries(test_dcu_698_appconn PRIVATE dcu_app_lib)


add_edge_test(test_dcu_698_p4_matrix test_dcu_698_p4_matrix.c)
target_include_directories(test_dcu_698_p4_matrix PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_p4_matrix PRIVATE dcu_app_lib)

add_edge_test(test_dcu_poller test_dcu_poller.c)

add_edge_test(test_dcu_meter_closed_loop test_dcu_meter_closed_loop.c)
target_include_directories(test_dcu_meter_closed_loop PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app" "${CMAKE_SOURCE_DIR}/targets/common/assembly/include")
target_link_libraries(test_dcu_meter_closed_loop PRIVATE dcu_app_lib)

add_edge_test(test_dcu_scale_benchmark test_dcu_scale_benchmark.c)

add_edge_test(test_adc_dsp_local test_adc_dsp_local.c)

# 追加链接集中器自治库，以彻底消除 undefined reference to dcu_*
target_link_libraries(test_dcu_inventory PRIVATE dcu_app_lib)
target_link_libraries(test_dcu_polling_loop PRIVATE dcu_app_lib)
target_link_libraries(test_dcu_storage PRIVATE dcu_app_lib)
target_link_libraries(test_dcu_integration PRIVATE dcu_app_lib)
target_link_libraries(test_dcu_router PRIVATE dcu_app_lib)
target_include_directories(test_dcu_north_source PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_north_source PRIVATE dcu_app_lib)
target_link_libraries(test_dcu_poller PRIVATE dcu_app_lib)
# 迟到回调用例直接捕获总线提交与备用 DI 决策：真实实现需要组合根/规则库。
target_link_options(test_dcu_poller PRIVATE -Wl,--wrap=edge_api_read_tag
                                             -Wl,--wrap=dcu_698_rules_retry_with_spare)
# IEC101 request-native 契约测试：只依赖 edge_io + edge_codec
target_link_libraries(test_driver_iec101 PRIVATE -Wl,--start-group edge_io edge_codec edge_linux_platform -Wl,--end-group)

# DL/T 645 纯 codec（ADR-002 S1）：只依赖 edge_io，不依赖任何产品
target_include_directories(test_dlt645_codec PRIVATE ${CMAKE_SOURCE_DIR}/components/edge_io/src)
target_link_libraries(test_dlt645_codec PRIVATE -Wl,--start-group edge_io edge_linux_platform -Wl,--end-group)
target_link_libraries(test_dcu_scale_benchmark PRIVATE dcu_app_lib)
# 本用例自带 edge_model_find 测试替身（生产端已是强定义），让测试 .o 的定义优先。
target_link_options(test_dcu_scale_benchmark PRIVATE -Wl,--allow-multiple-definition)
target_link_libraries(test_dcu PRIVATE dcu_app_lib)
target_link_libraries(test_dcu_advanced_modules PRIVATE dcu_app_lib)


add_executable(test_driver_registry_dcu test_dcu_driver_adapter.c)
target_include_directories(test_driver_registry_dcu PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_driver_registry_dcu PRIVATE -Wl,--start-group
    dcu_app_lib
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_codec
    edge_runtime
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_driver_registry_dcu COMMAND test_driver_registry_dcu)


# AEP-441 DCU 配网台区三相不平衡换相决策与 31 次谐波/暂态电能质量分析测试
add_executable(test_dcu_power_quality test_dcu_power_quality.c)
target_include_directories(test_dcu_power_quality PRIVATE
    ${CMAKE_SOURCE_DIR}/targets/dcu/app
)
target_link_libraries(test_dcu_power_quality PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_runtime
    dcu_app_lib
    edge_domain_dcu_grid
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_dcu_power_quality COMMAND test_dcu_power_quality)


# AEP-496 DCU DL/T 645/698 规约抓包器与三相谐波电能质量/换相看板测试
add_executable(test_web_dcu_power_quality test_web_dcu_power_quality.c)
target_include_directories(test_web_dcu_power_quality PRIVATE
    ${CMAKE_SOURCE_DIR}/targets/dcu/app
)
target_link_libraries(test_web_dcu_power_quality PRIVATE
    edge_domain_dcu_grid
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_dcu_power_quality COMMAND test_web_dcu_power_quality
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-497 全局实时 SOE 毫秒级事件流中心与告警瀑布流看板测试
add_executable(test_web_event_stream test_web_event_stream.c ../targets/dcu/app/dcu_soe_event_engine.c)
target_include_directories(test_web_event_stream PRIVATE
    ${CMAKE_SOURCE_DIR}/targets/dcu/app
)
target_link_libraries(test_web_event_stream PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_web_event_stream COMMAND test_web_event_stream
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# 阶段 2：电网物联高韧性与型式试验实战战役测试套件
add_executable(test_dcu_mutex_marathon test_dcu_mutex_marathon.c)
target_include_directories(test_dcu_mutex_marathon PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_mutex_marathon PRIVATE -Wl,--start-group dcu_app_lib edge_core pthread edge_linux_platform -Wl,--end-group)
add_test(NAME test_dcu_mutex_marathon COMMAND test_dcu_mutex_marathon)
if(ENABLE_TSAN)
    # SQLite internally takes G then C on the open path and C then G on close.
    # The suppression covers only SQLite's pthreadMutexEnter wrapper; first-party
    # pthread lock order is still reported.
    set_tests_properties(test_dcu_mutex_marathon PROPERTIES ENVIRONMENT
        "TSAN_OPTIONS=halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
endif()



add_edge_test(test_dcu_snf_wiring test_dcu_snf_wiring.c)
target_include_directories(test_dcu_snf_wiring PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_snf_wiring PRIVATE dcu_app_lib edge_sqlite_adapters)

add_edge_test(test_dcu_698_relay_control test_dcu_698_relay_control.c)
target_include_directories(test_dcu_698_relay_control PRIVATE "${CMAKE_SOURCE_DIR}/targets/dcu/app")
target_link_libraries(test_dcu_698_relay_control PRIVATE -Wl,--start-group dcu_app_lib edge_domain_dcu_grid edge_io_drivers m edge_linux_platform -Wl,--end-group)
target_compile_definitions(test_web_dcu_power_quality PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_definitions(test_web_event_stream PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
