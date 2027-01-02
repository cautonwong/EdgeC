# tests/suites/iems.cmake (generated split of tests/CMakeLists.txt)






# 2. 数据总线测试 (Data Plane)
add_edge_test(test_datahub test_datahub.c)

add_edge_test(test_app_host_server test_app_host_server.c
              ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c)
target_include_directories(test_app_host_server PRIVATE ${CMAKE_SOURCE_DIR}/sdk/c)
target_link_libraries(test_app_host_server PRIVATE edge_app_host cjson)

add_edge_test(test_oom_injection test_oom_injection.c)
target_link_libraries(test_oom_injection PRIVATE edge_app_host)
target_link_options(test_oom_injection PRIVATE -Wl,--wrap=malloc -Wl,--wrap=calloc
                    -Wl,--wrap=realloc)

add_edge_test(test_sdk_real_host_conformance test_sdk_real_host_conformance.c
              ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c)
target_include_directories(test_sdk_real_host_conformance PRIVATE ${CMAKE_SOURCE_DIR}/sdk/c)
target_link_libraries(test_sdk_real_host_conformance PRIVATE edge_app_host cjson)
target_compile_definitions(test_sdk_real_host_conformance PRIVATE
    EDGEC_VECTORS="${CMAKE_SOURCE_DIR}/sdk/conformance/vectors.json"
    EDGEC_ABI_STATUS="${CMAKE_SOURCE_DIR}/sdk/abi_status.json")

add_edge_test(test_iems_app_host_ports test_iems_app_host_ports.c
              ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c)
target_include_directories(test_iems_app_host_ports PRIVATE ${CMAKE_SOURCE_DIR}/sdk/c)
target_link_libraries(test_iems_app_host_ports PRIVATE cjson edge_sqlite_adapters)

add_edge_test(test_iems_app_host_v2_ports test_iems_app_host_v2_ports.c)
target_include_directories(test_iems_app_host_v2_ports PRIVATE
                           "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_app_host_v2_ports PRIVATE crypto_backend_test_support
                      edge_sqlite_adapters SQLite::SQLite3)

# Design 06 app point history: separate DB, batch append, retention/quota, 1m rollup.
add_edge_test(test_app_point_history test_app_point_history.c)
target_link_libraries(test_app_point_history PRIVATE edge_sqlite_adapters)

add_edge_test(test_app_host_process test_app_host_process.c)
target_link_libraries(test_app_host_process PRIVATE edge_app_host)
set_property(TEST test_app_host_process APPEND PROPERTY
    ENVIRONMENT "EDGEC_APP_HOST_PATH=$<TARGET_FILE:app-host>;EDGEC_ABI_PROBE_WASM=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/abi_probe.wasm;EDGEC_ABI_PROBE_OOB_WASM=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/abi_probe_oob.wasm")

add_executable(test_fake_app_host fake_app_host.c)

add_edge_test(test_iems_app_runtime test_iems_app_runtime.c)
target_include_directories(test_iems_app_runtime PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
add_dependencies(test_iems_app_runtime test_fake_app_host)
target_compile_definitions(test_iems_app_runtime PRIVATE
    IEMS_APP_RUNTIME_SOURCE="${CMAKE_SOURCE_DIR}/targets/iems/app/iems_app_runtime.c"
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden"
    IEMS_ALARM_REAL_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures")
set_property(TEST test_iems_app_runtime APPEND PROPERTY
    ENVIRONMENT "EDGEC_APP_HOST_PATH=$<TARGET_FILE:app-host>;EDGEC_ABI_PROBE_WASM=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/abi_probe.wasm;EDGEC_FAKE_APP_HOST_PATH=$<TARGET_FILE:test_fake_app_host>")

# P2-03b: native stand-in for the PF strategy wasm app (no wasm toolchain
# here); it links the pure decision module the future wasm package will port.
add_executable(ems_reactive_stub_app fixtures/ems_reactive_stub_app.c
               ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c
               ${CMAKE_SOURCE_DIR}/targets/iems/app/iems_pf_decision.c
               ${CMAKE_SOURCE_DIR}/targets/iems/app/iems_pf_safety.c)
target_include_directories(ems_reactive_stub_app PRIVATE ${CMAKE_SOURCE_DIR}/sdk/c
                             ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_link_libraries(ems_reactive_stub_app PRIVATE m)

add_edge_test(test_iems_reactive_stub_app test_iems_reactive_stub_app.c
              ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c)
target_include_directories(test_iems_reactive_stub_app PRIVATE ${CMAKE_SOURCE_DIR}/sdk/c)
target_compile_definitions(test_iems_reactive_stub_app PRIVATE
    EDGEC_REACTIVE_STUB_MANIFEST="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/ems_reactive_stub_manifest.json")
add_dependencies(test_iems_reactive_stub_app ems_reactive_stub_app)
set_property(TEST test_iems_reactive_stub_app APPEND PROPERTY
    ENVIRONMENT "EDGEC_REACTIVE_STUB_APP=$<TARGET_FILE:ems_reactive_stub_app>")

# Standalone link: test_edge_launcher copies itself as probe/app-host and runs
# as an unprivileged sandbox UID with LD_LIBRARY_PATH stripped, so avoid pulling
# in .local/ shared libraries (such as libddsc.so.11) from EDGE_TEST_GROUP.
add_executable(test_edge_launcher
    test_edge_launcher.c
    ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher/sandbox.c
    ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher/cgroup_delegate.c
    ${CMAKE_SOURCE_DIR}/infra/storage/edge_infra_storage/edge_fs_sync.c
    ${CMAKE_SOURCE_DIR}/infra/platform/src/edge_launcher_client.c
    ${CMAKE_SOURCE_DIR}/infra/platform/src/edge_launcher_spec.c)
target_include_directories(test_edge_launcher PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_app_host/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher)
target_link_libraries(test_edge_launcher PRIVATE
    edge_common_interface
    OpenSSL::Crypto
    cmocka::cmocka
    pthread dl rt m)
add_dependencies(test_edge_launcher edgeos-launcher edgeos-launcher-helper)
add_test(NAME test_edge_launcher COMMAND test_edge_launcher)
set_tests_properties(test_edge_launcher PROPERTIES TIMEOUT 180)
set(_launcher_test_env "EDGEC_LAUNCHER_PATH=$<TARGET_FILE:edgeos-launcher>")
if(ENABLE_ASAN)
    list(APPEND _launcher_test_env "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1")
endif()
if(ENABLE_TSAN)
    list(APPEND _launcher_test_env "TSAN_OPTIONS=halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
endif()
if(ENABLE_UBSAN)
    list(APPEND _launcher_test_env "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
endif()
set_tests_properties(test_edge_launcher PROPERTIES ENVIRONMENT "${_launcher_test_env}")
unset(_launcher_test_env)

add_edge_test(test_edge_app_data test_edge_app_data.c)
target_include_directories(test_edge_app_data PRIVATE ${CMAKE_SOURCE_DIR}/infra/platform/include)

add_edge_test(test_no_exec_filter test_no_exec_filter.c
              ${CMAKE_SOURCE_DIR}/targets/app-host/no_exec_filter.c)
target_include_directories(test_no_exec_filter PRIVATE ${CMAKE_SOURCE_DIR}/targets/app-host)

add_edge_test(test_rest_apps test_rest_apps.c)
target_link_libraries(test_rest_apps PRIVATE crypto_backend_test_support)
# Control write-denial guard: proves denied /api/v1/control never reaches the driver API.
target_link_options(test_rest_apps PRIVATE -Wl,--wrap=edge_api_control)


add_edge_test(test_iems_business_engines test_iems_business_engines.c)
target_include_directories(test_iems_business_engines PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_business_engines PRIVATE iems_app_lib)


add_edge_test(test_iems_advanced_delivery test_iems_advanced_delivery.c)
target_include_directories(test_iems_advanced_delivery PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_advanced_delivery PRIVATE iems_app_lib)


add_edge_test(test_iems_fire_interlock_tick test_iems_fire_interlock_tick.c)
target_include_directories(test_iems_fire_interlock_tick PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_fire_interlock_tick PRIVATE iems_app_lib)
target_compile_definitions(test_iems_fire_interlock_tick PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden")


add_edge_test(test_iems_bess_aggregate test_iems_bess_aggregate.c)
target_include_directories(test_iems_bess_aggregate PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_bess_aggregate PRIVATE iems_app_lib)


add_edge_test(test_iems_tou_demand test_iems_tou_demand.c)
target_include_directories(test_iems_tou_demand PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_tou_demand PRIVATE iems_app_lib)


add_edge_test(test_iems_coordinator_settings test_iems_coordinator_settings.c)
target_include_directories(test_iems_coordinator_settings PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_coordinator_settings PRIVATE iems_app_lib)


add_edge_test(test_iems_soc_keep test_iems_soc_keep.c)
target_include_directories(test_iems_soc_keep PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_soc_keep PRIVATE iems_app_lib)


add_edge_test(test_iems_soc_keep_cfg test_iems_soc_keep_cfg.c)
target_include_directories(test_iems_soc_keep_cfg PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_soc_keep_cfg PRIVATE iems_app_lib)


add_edge_test(test_iems_soc_strategy test_iems_soc_strategy.c)
target_include_directories(test_iems_soc_strategy PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_soc_strategy PRIVATE iems_app_lib)


add_edge_test(test_iems_strategy_priority test_iems_strategy_priority.c)
target_include_directories(test_iems_strategy_priority PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_strategy_priority PRIVATE iems_app_lib)


# P5-03d c2: typed loader (presence + lc_user_cfg/lc_cfg) to priority resolver adapter
add_edge_test(test_iems_strategy_priority_cfg test_iems_strategy_priority_cfg.c)
target_include_directories(test_iems_strategy_priority_cfg PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_compile_definitions(test_iems_strategy_priority_cfg PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden")
target_link_libraries(test_iems_strategy_priority_cfg PRIVATE iems_app_lib SQLite::SQLite3)


add_edge_test(test_iems_pf_decision test_iems_pf_decision.c)
target_include_directories(test_iems_pf_decision PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_decision PRIVATE iems_app_lib)


add_edge_test(test_iems_strategy_exec test_iems_strategy_exec.c)
target_include_directories(test_iems_strategy_exec PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_strategy_exec PRIVATE iems_app_lib)


add_edge_test(test_iems_strategy_exec_io test_iems_strategy_exec_io.c)
target_include_directories(test_iems_strategy_exec_io PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_strategy_exec_io PRIVATE iems_app_lib)

add_edge_test(test_iems_strategy_group test_iems_strategy_group.c)
target_include_directories(test_iems_strategy_group PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_strategy_group PRIVATE iems_app_lib)

add_edge_test(test_iems_coordinator_strategies test_iems_coordinator_strategies.c)
target_include_directories(test_iems_coordinator_strategies PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_coordinator_strategies PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_gain test_iems_pf_gain.c)
target_include_directories(test_iems_pf_gain PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_gain PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_command test_iems_pf_command.c)
target_include_directories(test_iems_pf_command PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_command PRIVATE iems_app_lib)


add_edge_test(test_iems_pf_alloc test_iems_pf_alloc.c)
target_include_directories(test_iems_pf_alloc PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_alloc PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_safety test_iems_pf_safety.c)
target_include_directories(test_iems_pf_safety PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_safety PRIVATE iems_app_lib)


add_edge_test(test_iems_pf_dispatch test_iems_pf_dispatch.c)
target_include_directories(test_iems_pf_dispatch PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_dispatch PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_safety_loop test_iems_pf_safety_loop.c)
target_include_directories(test_iems_pf_safety_loop PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_safety_loop PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_fault test_iems_pf_fault.c)
target_include_directories(test_iems_pf_fault PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_fault PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_overshoot test_iems_pf_overshoot.c)
target_include_directories(test_iems_pf_overshoot PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_overshoot PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_gate test_iems_pf_gate.c)
target_include_directories(test_iems_pf_gate PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_gate PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_cycle test_iems_pf_cycle.c)
target_include_directories(test_iems_pf_cycle PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_cycle PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_core test_iems_pf_core.c)
target_include_directories(test_iems_pf_core PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_core PRIVATE iems_app_lib)

add_edge_test(test_iems_pf_strategy test_iems_pf_strategy.c)
target_include_directories(test_iems_pf_strategy PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_pf_strategy PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_overload test_iems_ev_overload.c)
target_include_directories(test_iems_ev_overload PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_overload PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_trigger test_iems_ev_trigger.c)
target_include_directories(test_iems_ev_trigger PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_trigger PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_active test_iems_ev_active.c)
target_include_directories(test_iems_ev_active PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_active PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_alloc_fcfs test_iems_ev_alloc_fcfs.c)
target_include_directories(test_iems_ev_alloc_fcfs PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_alloc_fcfs PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_alloc_avg test_iems_ev_alloc_avg.c)
target_include_directories(test_iems_ev_alloc_avg PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_alloc_avg PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_alloc_base test_iems_ev_alloc_base.c)
target_include_directories(test_iems_ev_alloc_base PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_alloc_base PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_setpoints test_iems_ev_setpoints.c)
target_include_directories(test_iems_ev_setpoints PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_setpoints PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_alloc_follow_need test_iems_ev_alloc_follow_need.c)
target_include_directories(test_iems_ev_alloc_follow_need PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_alloc_follow_need PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_phase test_iems_ev_phase.c)


add_edge_test(test_iems_ev_alloc_plan test_iems_ev_alloc_plan.c)
target_include_directories(test_iems_ev_alloc_plan PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_alloc_plan PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_run test_iems_ev_run.c)
target_include_directories(test_iems_ev_run PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_run PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_hub_piles test_iems_ev_hub_piles.c)
target_include_directories(test_iems_ev_hub_piles PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_hub_piles PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_hub_step test_iems_ev_hub_step.c)
target_include_directories(test_iems_ev_hub_step PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_hub_step PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_chain test_iems_ev_chain.c)
target_include_directories(test_iems_ev_chain PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_chain PRIVATE iems_app_lib)

add_edge_test(test_iems_strategy_host test_iems_strategy_host.c)
target_include_directories(test_iems_strategy_host PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_strategy_host PRIVATE iems_app_lib)

add_edge_test(test_iems_strategy_host_cfg test_iems_strategy_host_cfg.c)
target_include_directories(test_iems_strategy_host_cfg PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_strategy_host_cfg PRIVATE iems_app_lib)

add_edge_test(test_iems_sample_filter test_iems_sample_filter.c)
target_include_directories(test_iems_sample_filter PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_sample_filter PRIVATE iems_app_lib)

add_edge_test(test_iems_strategy_samples test_iems_strategy_samples.c)
target_include_directories(test_iems_strategy_samples PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_strategy_samples PRIVATE iems_app_lib)

add_edge_test(test_iems_runtime_port test_iems_runtime_port.c)
target_include_directories(test_iems_runtime_port PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_runtime_port PRIVATE iems_app_lib)

add_edge_test(test_iems_app_observe test_iems_app_observe.c)
target_include_directories(test_iems_app_observe PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_app_observe PRIVATE iems_app_lib)

add_edge_test(test_iems_app_observe_app test_iems_app_observe_app.c)
target_include_directories(test_iems_app_observe_app PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_compile_definitions(test_iems_app_observe_app PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden")
target_link_libraries(test_iems_app_observe_app PRIVATE iems_app_lib SQLite::SQLite3)

add_edge_test(test_iems_app_teardown test_iems_app_teardown.c)
target_include_directories(test_iems_app_teardown PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_compile_definitions(test_iems_app_teardown PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden")
target_link_libraries(test_iems_app_teardown PRIVATE iems_app_lib SQLite::SQLite3)

add_edge_test(test_iems_power_stable test_iems_power_stable.c)
target_include_directories(test_iems_power_stable PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_power_stable PRIVATE iems_app_lib)

add_edge_test(test_iems_bess_expansion_state test_iems_bess_expansion_state.c)
target_include_directories(test_iems_bess_expansion_state PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_bess_expansion_state PRIVATE iems_app_lib)

add_edge_test(test_iems_bess_expansion_power test_iems_bess_expansion_power.c)
target_include_directories(test_iems_bess_expansion_power PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_bess_expansion_power PRIVATE iems_app_lib)

add_edge_test(test_iems_bess_cycle test_iems_bess_cycle.c)
target_include_directories(test_iems_bess_cycle PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_bess_cycle PRIVATE iems_app_lib)
target_include_directories(test_iems_ev_phase PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_phase PRIVATE iems_app_lib)

add_edge_test(test_iems_ev_strategy test_iems_ev_strategy.c)
target_include_directories(test_iems_ev_strategy PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_link_libraries(test_iems_ev_strategy PRIVATE iems_app_lib)


# 特殊用例: test_scheduler (Mock Time)
add_executable(test_scheduler test_scheduler.c mock_time.c)
target_link_libraries(test_scheduler PRIVATE -Wl,--start-group
    edge_io
    edge_stream
    edge_core
    edge_codec
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_scheduler COMMAND test_scheduler)


# 特殊用例: test_northbound_mqtt (Mock MQTT)
add_executable(test_northbound_mqtt 
    test_northbound_mqtt.c
    mock_mqtt.c
)
target_link_libraries(test_northbound_mqtt PRIVATE -Wl,--start-group
    edge_io
    edge_stream
    edge_core
    edge_codec
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
target_link_options(test_northbound_mqtt PRIVATE "-Wl,--allow-multiple-definition")
add_test(NAME test_northbound_mqtt COMMAND test_northbound_mqtt)

# P4-03c 下行端到端：传输回调 → IEMS 适配器 → 控制写/ack（含失败与重复帧）
add_edge_test(test_northbound_downlink_e2e test_northbound_downlink_e2e.c)
target_include_directories(test_northbound_downlink_e2e PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_north/src)

# G3：MQTT 上行端到端（真 mosquitto + 真 Paho + MqttJson 驱动）
add_edge_test(test_northbound_mqtt_e2e test_northbound_mqtt_e2e.c)

# G3：OPC UA 服务端 E2E（真 open62541 UA_Server + UA_Client）
add_edge_test(test_opcua_server_e2e test_opcua_server_e2e.c)
target_link_libraries(test_opcua_server_e2e PRIVATE open62541::open62541
    edge_opcua_history_sqlite)

# OPC UA 服务端校验/点位/方法/生命周期错误路径
add_edge_test(test_opcua_server_paths test_opcua_server_paths.c)
target_link_libraries(test_opcua_server_paths PRIVATE open62541::open62541)

# G3：OPC UA 产品接线（iems_app_assemble 起服务；配置门控/动态端口/写边界）
add_edge_test(test_iems_opcua_wiring test_iems_opcua_wiring.c)
target_include_directories(test_iems_opcua_wiring PRIVATE
    "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_compile_definitions(test_iems_opcua_wiring PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden")
target_link_libraries(test_iems_opcua_wiring PRIVATE
    iems_app_lib SQLite::SQLite3 open62541::open62541)

# Vendor product path: OPC UA expert methods -> vendor adapter -> aggregate root.
add_edge_test(test_iems_vendor_product test_iems_vendor_product.c)
target_include_directories(test_iems_vendor_product PRIVATE
    "${CMAKE_SOURCE_DIR}/targets/iems/app"
    "${CMAKE_SOURCE_DIR}/targets/iems/app/vendor")
target_compile_definitions(test_iems_vendor_product PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden")
target_link_libraries(test_iems_vendor_product PRIVATE
    iems_app_lib SQLite::SQLite3 open62541::open62541)

# Acceptance probe for the product-level vendor replay harness.
add_executable(opcua_method_probe
    ${CMAKE_SOURCE_DIR}/acceptance/vendor_product/opcua_method_probe.c)
target_link_libraries(opcua_method_probe PRIVATE open62541::open62541)
set_target_properties(opcua_method_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/acceptance/bin")


add_edge_test(test_iems_full_stack test_iems_full_stack.c)

add_edge_test(test_iems_node test_iems_node.c)
# P5-03e-D2：node SOC 夹点单一来源，源文件无 98/5 字面量
target_compile_definitions(test_iems_node PRIVATE
    IEMS_NODE_SOURCE="${CMAKE_SOURCE_DIR}/targets/iems/app/iems_node.c")

add_edge_test(test_iems_execution_port test_iems_execution_port.c)

# P5-03b c20：8005 单一 writer sink（来源/模式门、夹、死区、每源计数）
add_edge_test(test_iems_pcs_sink test_iems_pcs_sink.c)

# G2 pilot: PCS read capability state/coverage and the trap vectors.
add_edge_test(test_iems_capability_state test_iems_capability_state.c)
target_include_directories(test_iems_capability_state PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_link_libraries(test_iems_capability_state PRIVATE iems_app_lib)
# G2: launch.json startup old/shadow/new wiring and the boot-time control gate.
add_edge_test(test_iems_capability_launch test_iems_capability_launch.c)
target_include_directories(test_iems_capability_launch PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")
target_compile_definitions(test_iems_capability_launch PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden")
target_link_libraries(test_iems_capability_launch PRIVATE iems_app_lib SQLite::SQLite3)
target_link_options(test_iems_capability_launch PRIVATE -Wl,--wrap=edge_api_write_tag_ex)
add_edge_test(test_iems_pcs_traps test_iems_pcs_traps.c)
target_include_directories(test_iems_pcs_traps PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_link_libraries(test_iems_pcs_traps PRIVATE iems_app_lib)

# W2-03：唯一 SOC 策略（默认值/夹/充放门/keep 阈值）
add_edge_test(test_iems_soc_policy test_iems_soc_policy.c)

# W2-03：策略 -> BESS 聚合 -> 解析从站 -> 验证回执；消防 trip 无条件覆盖
add_edge_test(test_iems_control_loop test_iems_control_loop.c)

# P1-08a c1：影子模式下行硬闸（注入端口、四条控制路径、DataHub 控制值不变）
add_edge_test(test_iems_shadow_gate test_iems_shadow_gate.c)
# REST 下行入口注入缝：被拒请求不得进入 edge_api 的 raw IO / write_tag。
target_link_options(test_iems_shadow_gate PRIVATE -Wl,--wrap=edge_api_raw_io
                                                    -Wl,--wrap=edge_api_raw_io_ex
                                                    -Wl,--wrap=edge_api_write_tag)

# P4-03c1 B5 回归：无 IO 总线必须恰好一次完成，池不泄漏
add_edge_test(test_iems_noio_completion test_iems_noio_completion.c)

# 编译选项加固
target_link_options(test_integration PRIVATE -Wl,--wrap=io_submit)


# 控制写闭环：tag -> 轮询路由 -> 聚合根 -> 执行端口，钉住北向适配器接线
add_edge_test(test_iems_control_route_e2e test_iems_control_route_e2e.c)
target_link_libraries(test_iems_control_route_e2e PRIVATE SQLite::SQLite3)


# AEP-204 任务装载与环境安全回退定向单测
add_edge_test(test_iems_task_loader test_iems_task_loader.c)
target_include_directories(test_iems_task_loader PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include)
target_link_libraries(test_iems_task_loader PRIVATE -Wl,--start-group iems_app_lib edge_stream edge_infra edge_infra_security SQLite::SQLite3 edge_linux_platform -Wl,--end-group)


# P6-04b 转换产物加载：golden 正例、负例、SQLite 路由与转换器联动
add_edge_test(test_iems_config_loader test_iems_config_loader.c)
target_include_directories(test_iems_config_loader PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_compile_definitions(test_iems_config_loader PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden"
    IEMS_CONFIG_PYTHON="${Python3_EXECUTABLE}"
    IEMS_CONFIG_SCHEMA_TOOL="${CMAKE_SOURCE_DIR}/tools/migration/config_schema.py")
target_link_libraries(test_iems_config_loader PRIVATE iems_app_lib SQLite::SQLite3)

# Guard: iems_config_get must read past the old 128-entry env snapshot cap.
add_edge_test(test_iems_config_env_limit test_iems_config_env_limit.c)
target_include_directories(test_iems_config_env_limit PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_link_libraries(test_iems_config_env_limit PRIVATE iems_app_lib)


# P2-02a 转换后的 ems/lc 设置：golden 字段、三值 source、无半加载、app getter
add_edge_test(test_iems_pcs_settings test_iems_pcs_settings.c)
target_include_directories(test_iems_pcs_settings PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_compile_definitions(test_iems_pcs_settings PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden")
target_link_libraries(test_iems_pcs_settings PRIVATE iems_app_lib SQLite::SQLite3)


# P1-07a 转换后的 per-LC 点位覆盖：golden、三值 source、原子失败、装配拒启
add_edge_test(test_iems_lc_user_cfg test_iems_lc_user_cfg.c)
target_include_directories(test_iems_lc_user_cfg PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_compile_definitions(test_iems_lc_user_cfg PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden")
target_link_libraries(test_iems_lc_user_cfg PRIVATE iems_app_lib SQLite::SQLite3)


# P3-01b BMSER-BIN IPC 契约：真实文件计数、字段语义、边界拒绝
add_edge_test(test_iems_bmser_ipc test_iems_bmser_ipc.c)
target_include_directories(test_iems_bmser_ipc PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_compile_definitions(test_iems_bmser_ipc PRIVATE
    IEMS_BMSER_IPC_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures")

add_test(NAME test_iems_config_loader_linked
         COMMAND ${CMAKE_COMMAND}
                 -DTEST_BIN=$<TARGET_FILE:test_iems_config_loader>
                 -DPYTHON=${Python3_EXECUTABLE}
                 -DCONVERTER=${CMAKE_SOURCE_DIR}/tools/migration/convert_config.py
                 -DSOURCE=${CMAKE_SOURCE_DIR}/tests/guards/fixtures/config_convert_src
                 -DOUT=${CMAKE_BINARY_DIR}/config_loader_linked
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/run_config_loader_linked.cmake)
set_tests_properties(test_iems_config_loader_linked PROPERTIES TIMEOUT 180)

add_test(NAME test_iems_config_loader_assembly
         COMMAND ${CMAKE_COMMAND}
                 -DIEMS_BIN=$<TARGET_FILE:iems>
                 -DWORK=${CMAKE_BINARY_DIR}/config_loader_assembly
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/run_config_loader_assembly.cmake)
set_tests_properties(test_iems_config_loader_assembly PROPERTIES TIMEOUT 60)
# The iems binary opens SQLite during assembly/teardown; attach the existing
# SQLite pthreadMutexEnter suppression while keeping fail-closed halt_on_error=1.
if(ENABLE_TSAN)
    set_tests_properties(test_iems_config_loader_assembly PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
endif()


# P3-00 厂商语义 vtable 框架：注册表、六类策略与 tag 端口行为
add_edge_test(test_iems_vendor_semantics test_iems_vendor_semantics.c)
target_link_libraries(test_iems_vendor_semantics PRIVATE iems_vendor)


# P1-02 点位模型骨架：名称往返、槽位边界与旧名依赖登记
add_edge_test(test_iems_point_model test_iems_point_model.c)
target_link_libraries(test_iems_point_model PRIVATE iems_points)


add_edge_test(test_iems_tag_catalog test_iems_tag_catalog.c)
target_link_libraries(test_iems_tag_catalog PRIVATE iems_points)


# P5-03b c15 协议点表路由守卫：每个非 local-only metadata tag 至少一条协议路由
add_edge_test(test_iems_protocol_routes test_iems_protocol_routes.c)

# P5-04a 告警定义仓库：真实 alarm_def 计数、严格 JSON 边界、重复键查询顺序与容量
# 默认用仓库内逐字节夹具，CI 不依赖 v3 checkout；文件缺失时测试失败而非跳过。
# 可用 -DIEMS_ALARM_REAL_DIR=<dir> 覆盖，覆盖路径缺失同样失败。
set(IEMS_ALARM_REAL_DIR "${CMAKE_SOURCE_DIR}/tests/fixtures"
    CACHE PATH "alarm_def.json directory for the P5-04a real-file test (default: in-repo fixture)")

add_edge_test(test_iems_alarm_registry test_iems_alarm_registry.c)
target_include_directories(test_iems_alarm_registry PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_compile_definitions(test_iems_alarm_registry PRIVATE
    IEMS_ALARM_REAL_DIR="${IEMS_ALARM_REAL_DIR}")


# P5-04a-1 启动接线：按站点语言从 EDGE_CONFIG_DIR/alarminfo/<lang>/ 装载；
# 缺文件/坏文件/未知语言拒启。真实 zh_CN 与 en_US 文件走启动路径。
add_edge_test(test_iems_alarm_startup test_iems_alarm_startup.c)
target_include_directories(test_iems_alarm_startup PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_compile_definitions(test_iems_alarm_startup PRIVATE
    IEMS_CONFIG_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tools/migration/golden"
    IEMS_ALARM_REAL_DIR="${IEMS_ALARM_REAL_DIR}")
target_link_libraries(test_iems_alarm_startup PRIVATE iems_app_lib SQLite::SQLite3)


# P5-04a 实时告警表：raise/ack/recover/suppress 迁移、no-op、容量与映射端口
add_edge_test(test_iems_alarm_state test_iems_alarm_state.c)
target_include_directories(test_iems_alarm_state PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)


# IEMS-G4 告警管理面（提案实现，待 operator ratification）：SQLite 状态机、
# 重启持久化、REST 分发、UDS 信封与"不写控制面"边界
add_edge_test(test_iems_alarm_management test_iems_alarm_management.c)
target_include_directories(test_iems_alarm_management PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_link_libraries(test_iems_alarm_management PRIVATE SQLite::SQLite3)


# IEMS-EDGEC-DIDO-ALARM：DIDO_REG0..9 点表/北向读 + 条件评估器 raise/recover/fail-closed
add_edge_test(test_iems_dido_alarm test_iems_dido_alarm.c)
target_include_directories(test_iems_dido_alarm PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_link_libraries(test_iems_dido_alarm PRIVATE iems_app_lib SQLite::SQLite3)


# P6-02b 硬件健康阈值门控：门控表/纯求值/源端口 + 真 DataHub 点位
add_edge_test(test_iems_health_monitor test_iems_health_monitor.c)


add_edge_test(test_iems_tag_map test_iems_tag_map.c)


# AEP-301 / AEP-302 契约生成式驱动注册表测试 (IEMS, DCU 参数化覆盖)
add_edge_test(test_driver_registry test_driver_registry.c)
target_include_directories(test_driver_registry PRIVATE "${CMAKE_SOURCE_DIR}/targets/iems/app")




# AEP-304 DX 自动化集成测试（二开驱动声明即调度）
add_executable(test_dx_scaffolding test_dx_scaffolding.c)
target_link_libraries(test_dx_scaffolding PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_codec
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_dx_scaffolding COMMAND test_dx_scaffolding)


# AEP-352 TagID 兼容分域与别名映射单测
add_executable(test_tag_domains_and_aliases test_tag_domains_and_aliases.c)
target_link_libraries(test_tag_domains_and_aliases PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_codec
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_tag_domains_and_aliases COMMAND test_tag_domains_and_aliases)


# AEP-353 ACL 防腐层单测 (Anti-Corruption Layer)
add_executable(test_anti_corruption_engine test_anti_corruption_engine.c)
target_link_libraries(test_anti_corruption_engine PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_codec
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_anti_corruption_engine COMMAND test_anti_corruption_engine)


# AEP-354 核心业务场景集成测试 (DCU LineLoss/Outage 3011, IEMS Anti-Reverse/TOU Arbitrage)
add_executable(test_domain_scenarios test_domain_scenarios.c)
target_link_libraries(test_domain_scenarios PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_codec
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_domain_scenarios COMMAND test_domain_scenarios)


# AEP-401 SDK 公共头文件体系单测 (include/edgeos/edgeos.h)
add_executable(test_sdk_public_headers test_sdk_public_headers.c)
target_link_libraries(test_sdk_public_headers PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_codec
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_sdk_public_headers COMMAND test_sdk_public_headers)




# AEP-405 edge-cli migrate 跨版本迁移向导集成测试
add_executable(test_cli_migrate test_cli_migrate.c)
target_link_libraries(test_cli_migrate PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_cli_migrate COMMAND test_cli_migrate
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# AEP-406 二开工程师手册物理一致性自动化测试
add_executable(test_developer_manuals test_developer_manuals.c)
target_link_libraries(test_developer_manuals PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_developer_manuals COMMAND test_developer_manuals
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})


# ARCH-DEEP-01 DataHub 细粒度事件订阅与过滤分发引擎测试与基准
add_executable(test_datahub_subscription test_datahub_subscription.c)
target_link_libraries(test_datahub_subscription PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_datahub_subscription COMMAND test_datahub_subscription)


# [ADR-002] test_driver_orchestrator 已随内置轮询器一起删除：
# 它测的 driver_manager_start_auto_polling/add_poll_target 是第三套轮询实现，
# 与 dcu_poller / edge_api 重复且无产品使用。

# ARCH-DEEP-03 时序存储、WAL 崩溃一致性与 SnF 统一仓储测试
# 已随 review #20 删除无生产调用的 edge_telemetry_store 与 test_telemetry_store_crash。

# ARCH-DEEP-04 流计算 DAG 管道声明式自装配引擎测试
add_executable(test_stream_yaml_assembly test_stream_yaml_assembly.c)
target_link_libraries(test_stream_yaml_assembly PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_stream_yaml_assembly COMMAND test_stream_yaml_assembly)

# ARCH-DDS-01 Cyclone DDS 工业级能力深化与分布式网状通信测试
if(CONFIG_EDGE_INFRA_DDS AND HAVE_DDS_HEADERS)

add_executable(test_datahub_dds_mesh test_datahub_dds_mesh.c)
target_include_directories(test_datahub_dds_mesh PRIVATE
    ${CMAKE_BINARY_DIR}/idl_generated
)
target_link_libraries(test_datahub_dds_mesh PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cyclonedds
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_datahub_dds_mesh COMMAND test_datahub_dds_mesh)
# 豁免登记（check_tsan_policy.py 唯一白名单）：race 在 third-party/cyclonedds
# 的 socket 层，不在本仓库代码里；关掉 TSAN 的 race 判定，避免第三方实现让
# 本仓库的门禁变红。
if(ENABLE_TSAN)
    set_tests_properties(test_datahub_dds_mesh PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=0:suppress_equal_stacks=1:die_after_fork=0:exitcode=0")
endif()


# AEP-451: 工业四遥分级 QoS 策略矩阵与自适应 DataWriter/DataReader 引擎测试 (Issue #143)
add_executable(test_dds_qos_matrix test_dds_qos_matrix.c)
target_include_directories(test_dds_qos_matrix PRIVATE
    ${CMAKE_SOURCE_DIR}/contracts/idl/generated
    ${CMAKE_BINARY_DIR}/idl_generated
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
)
target_link_libraries(test_dds_qos_matrix PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cyclonedds
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_dds_qos_matrix COMMAND test_dds_qos_matrix)
# 豁免登记（check_tsan_policy.py 唯一白名单）：与 test_datahub_dds_mesh 相同的
# Cyclone DDS 第三方 teardown race（ddsi_serdata_unref free vs ddsrt_sendmsg
# read）；this test uses a bare add_test, so it does not inherit add_edge_test's
# TSan policy.
if(ENABLE_TSAN)
    set_tests_properties(test_dds_qos_matrix PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=0:suppress_equal_stacks=1:die_after_fork=0:exitcode=0")
endif()

# These targets include the generated IDL headers. Without the dependency,
# ninja can compile them before generate_idls rewrites the headers, and the
# next `ninja -n` then reports stale objects on a fresh build.
if(EXISTS "${IDLC_BIN}")
    add_dependencies(edge_infra generate_idls)
    add_dependencies(test_datahub_dds_mesh generate_idls)
    add_dependencies(test_dds_idl_codec generate_idls)
    add_dependencies(test_dds_qos_matrix generate_idls)
endif()
# 插桩构建下每次操作的开销被 instrument 放大，微秒级预算不再代表真实延迟。
if(ENABLE_ASAN OR ENABLE_TSAN OR ENABLE_UBSAN)
    if(TARGET test_dcu_scale_benchmark)
        target_compile_definitions(test_dcu_scale_benchmark PRIVATE EDGE_SANITIZER_BUILD=1)
    endif()
endif()
endif()


# AEP-440 IEMS 工商业储能需量控制、分时电价排程与 100ms 快速防逆流测试
add_executable(test_iems_energy_strategy test_iems_energy_strategy.c ../targets/iems/app/iems_microgrid_coordinator.c)
target_include_directories(test_iems_energy_strategy PRIVATE
    ${CMAKE_SOURCE_DIR}/targets/iems/app
)
target_link_libraries(test_iems_energy_strategy PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_runtime
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_iems_energy_strategy COMMAND test_iems_energy_strategy)


add_edge_test(test_iems_connectivity test_iems_connectivity.c)
add_edge_test(test_iems_north_iec104 test_iems_iec104_north.c)


# IEMS-ARCH-D60a：accept 路径阻塞探针。测试 TU 直接包含实现文件并用桩替换
# io/bus 依赖，驱动真实 accept 回调；不链接 iems_app_lib 以免同名符号冲突。
add_executable(test_iems_north_accept_block test_iems_north_accept_block.c
    ${CMAKE_SOURCE_DIR}/infra/platform/src/edge_uds_security.c)
target_include_directories(test_iems_north_accept_block PRIVATE
    ${CMAKE_SOURCE_DIR}/infra/platform/include
    ${CMAKE_SOURCE_DIR}/targets/iems/app
    ${CMAKE_SOURCE_DIR}/foundation/include
    ${CMAKE_SOURCE_DIR}/components/edge_session/include
    ${CMAKE_SOURCE_DIR}/components/edge_api/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/src
    ${CMAKE_SOURCE_DIR}/components/edge_io/src/requests
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/components/edge_north/include
    ${CMAKE_SOURCE_DIR}/infra/drivers/io_drivers/include
    ${CMAKE_SOURCE_DIR}/components/modbus_codec/include
)
target_link_libraries(test_iems_north_accept_block PRIVATE libuv::uv_a pthread dl rt m)
add_test(NAME test_iems_north_accept_block COMMAND test_iems_north_accept_block)
set_tests_properties(test_iems_north_accept_block PROPERTIES TIMEOUT 30)


# edge_uds_bind: missing parent directory reports UV_ENOENT (handover §4.9),
# and the mode-0660 bind path still works. Plain target like
# test_iems_north_accept_block so the focused test does not pull the product
# closure; edge_common_interface keeps the repo warning flags.
add_executable(test_edge_uds_security test_edge_uds_security.c
    ${CMAKE_SOURCE_DIR}/infra/platform/src/edge_uds_security.c)
target_include_directories(test_edge_uds_security PRIVATE
    ${CMAKE_SOURCE_DIR}/infra/platform/include)
target_link_libraries(test_edge_uds_security PRIVATE
    edge_common_interface libuv::uv_a cmocka::cmocka pthread dl rt m)
add_test(NAME test_edge_uds_security COMMAND test_edge_uds_security)
set_tests_properties(test_edge_uds_security PROPERTIES TIMEOUT 30)


add_edge_test(test_iems_southbound_transport test_iems_southbound_transport.c)

add_edge_test(test_iems_southbound_uart_pty test_iems_southbound_uart_pty.c)

add_edge_test(test_iems_modbus_rtu_uart_pty test_iems_modbus_rtu_uart_pty.c)

add_edge_test(test_iems_modbus_tcp_loopback test_iems_modbus_tcp_loopback.c)

add_edge_test(test_iems_tcp_link test_iems_tcp_link.c)

add_edge_test(test_iems_dlt645_uart_pty test_iems_dlt645_uart_pty.c)

add_edge_test(test_iems_ydt1363_uart_pty test_iems_ydt1363_uart_pty.c)

add_edge_test(test_datahub_subscription_capacity test_datahub_subscription_capacity.c)

# Plain add_test() targets must get the same sanitizer policy as add_edge_test().
# Append so per-test ENVIRONMENT values (EDGEC_APPCTL_PATH, EDGEC_APP_HOST_PATH,
# EDGEC_ABI_PROBE_WASM) survive the ASAN pass.
if(ENABLE_ASAN)
    get_property(_edge_all_tests DIRECTORY PROPERTY TESTS)
    set_property(TEST ${_edge_all_tests} APPEND PROPERTY ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1")
endif()

find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME test_iems_cli_mcp
         COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_iems_cli_mcp.sh $<TARGET_FILE:iems-cli>)
set_tests_properties(test_iems_cli_mcp PROPERTIES TIMEOUT 60
    ENVIRONMENT "EDGE_SNAP_PATH=${CMAKE_BINARY_DIR}/test_iems_cli_mcp.snap;EDGE_WAL_PATH=${CMAKE_BINARY_DIR}/test_iems_cli_mcp.wal")

# G4 Consumer: MCP reads the product's persisted point store through the
# injected edge_mcp_point_store_tool_port, and never invents a missing value.
add_edge_test(test_iems_mcp_session test_iems_mcp_session.c)
target_include_directories(test_iems_mcp_session PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mcp/include)
target_link_libraries(test_iems_mcp_session PRIVATE edge_mcp cjson)


# IEMS-EDGEC-DIDO-ALARM stage 1: template-backed point catalog, trim, fail-closed
add_edge_test(test_iems_template_catalog test_iems_template_catalog.c)
target_include_directories(test_iems_template_catalog PRIVATE ${CMAKE_SOURCE_DIR}/targets/iems/app)
target_link_libraries(test_iems_template_catalog PRIVATE iems_app_lib SQLite::SQLite3)

# W2-06: product.<p>.<name> profile -> native id -> tag translation.
add_executable(test_iems_product_profile test_iems_product_profile.c
    ${CMAKE_SOURCE_DIR}/targets/iems/mappings/iems_product_profile.c)
target_include_directories(test_iems_product_profile PRIVATE
    ${CMAKE_SOURCE_DIR}/targets/iems/mappings
    ${CMAKE_SOURCE_DIR}/components/data_plane/point_store/include
    ${CMAKE_SOURCE_DIR}/foundation/include)
target_link_libraries(test_iems_product_profile PRIVATE edge_point_store cmocka::cmocka)
add_test(NAME test_iems_product_profile COMMAND test_iems_product_profile)
set_tests_properties(test_iems_product_profile PROPERTIES TIMEOUT 60)

add_edge_test(test_adc_driver test_adc_driver.c)
