# tests/suites/core.cmake (generated split of tests/CMakeLists.txt)

# 1. 核心框架测试 (Framework)
add_edge_test(test_version test_version.c)

add_edge_test(test_is_enabled test_is_enabled.c)

add_edge_test(test_edge_log test_edge_log.c)

add_edge_test(test_net_buf test_net_buf.c)

add_edge_test(test_shmring test_shmring.c)

add_edge_test(test_waveform_shm_hotpath test_waveform_shm_hotpath.c
    ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq/waveform_pq.c
    ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq/waveform_shm.c)
target_include_directories(test_waveform_shm_hotpath PRIVATE
    ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq)
if(ENABLE_ASAN OR ENABLE_TSAN OR ENABLE_UBSAN)
    target_compile_definitions(test_waveform_shm_hotpath PRIVATE EDGE_SANITIZER_BUILD=1)
endif()

add_edge_test(test_waveform_shm_comtrade_e2e test_waveform_shm_comtrade_e2e.c
    ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq/waveform_pq.c
    ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq/waveform_shm.c
    ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq/waveform_comtrade.c
    ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq/waveform_shm_comtrade.c)
target_include_directories(test_waveform_shm_comtrade_e2e PRIVATE
    ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq)

add_edge_test(test_edge_tlv test_edge_tlv.c)

add_edge_test(test_arbiter test_arbiter.c)

add_edge_test(test_edge_periodic_clock test_edge_periodic_clock.c)

add_edge_test(test_dlt698_axdr test_dlt698_axdr.c)

add_edge_test(test_dlt698_action test_dlt698_action.c)

# W2-F02: encode bounds (sa->len, short net_buf) and reserved L bits
add_edge_test(test_dlt698_codec_bounds test_dlt698_codec_bounds.c)

# 698 [2] NormalList：一次读多个 OAD 的字节级对照
add_edge_test(test_dlt698_get_list test_dlt698_get_list.c)

# 645 控制帧（1CH 跳合闸）：字节级对照标准 7.13，不能靠"跑通"证明
add_edge_test(test_dlt645_control test_dlt645_control.c)


add_edge_test(test_dlt698_conformance_suite test_dlt698_conformance_suite.c)





add_edge_test(test_passthrough test_passthrough.c)

add_edge_test(test_memfd_seals test_memfd_seals.c)

add_edge_test(test_fuzz_datahub test_fuzz_datahub.c)

add_edge_test(test_sqlite_service test_sqlite_service.c)

add_edge_test(test_w1_04_linux test_w1_04_linux.c)

add_edge_test(test_sqlite_app_registry test_sqlite_app_registry.c)

add_edge_test(test_sqlite_migration test_sqlite_migration.c)

add_edge_test(test_edge_app_mgr test_edge_app_mgr.c)
# 插桩构建下 loop CPU 和调度抖动被放大，5ms 预算不再代表真实延迟。
if(ENABLE_ASAN OR ENABLE_TSAN OR ENABLE_UBSAN)
    target_compile_definitions(test_edge_app_mgr PRIVATE EDGE_SANITIZER_BUILD=1)
endif()

add_edge_test(test_app_upgrade_grants test_app_upgrade_grants.c)
target_include_directories(test_app_upgrade_grants PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/src)

add_edge_test(test_app_manifest test_app_manifest.c)

add_edge_test(test_app_manifest_schema
    test_app_manifest_schema.c
    ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher/eapp_verify.c)
target_include_directories(test_app_manifest_schema PRIVATE
    ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher
    ${CMAKE_SOURCE_DIR}/components/edge_app_host/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include)
target_link_libraries(test_app_manifest_schema PRIVATE cjson OpenSSL::Crypto)

add_edge_test(test_app_settings test_app_settings.c)

add_edge_test(test_app_pressure test_app_pressure.c)

add_edge_test(test_edge_authz test_edge_authz.c)

add_edge_test(test_edge_authz_sqlite test_edge_authz_sqlite.c)

add_edge_test(test_app_secret test_app_secret.c)
target_link_libraries(test_app_secret PRIVATE crypto_backend_test_support)

add_edge_test(test_app_task test_app_task.c)

add_edge_test(test_app_backfill test_app_backfill.c)

add_edge_test(test_edge_wasm_imports test_edge_wasm_imports.c)

add_edge_test(test_edge_eapp test_edge_eapp.c)

add_edge_test(test_launcher_egress_policy test_launcher_egress_policy.c
              ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher/egress_broker.c)
target_include_directories(test_launcher_egress_policy PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher)

add_edge_test(test_launcher_cgroup_delegate test_launcher_cgroup_delegate.c
              ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher/cgroup_delegate.c
              ${CMAKE_SOURCE_DIR}/infra/storage/edge_infra_storage/edge_fs_sync.c
              ${CMAKE_SOURCE_DIR}/infra/platform/src/edge_launcher_spec.c)
target_include_directories(test_launcher_cgroup_delegate PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_app_host/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher)

add_edge_test(test_edge_backup test_edge_backup.c)

add_edge_test(test_app_export test_app_export.c)

# D-60: atomic registry transaction, zero-SQL hot path, storage quota.
add_edge_test(test_app_grant_cache_zero_sql test_app_grant_cache_zero_sql.c)
target_link_libraries(test_app_grant_cache_zero_sql PRIVATE edge_sqlite_adapters
                      edge_app_host_runtime)
add_edge_test(test_extension_app_host_v2 test_extension_app_host_v2.c)
target_link_libraries(test_extension_app_host_v2 PRIVATE edge_app_host_runtime
                      SQLite::SQLite3 cjson)
if(TARGET iems_app_lib AND TARGET dcu_app_lib)
    add_edge_test(test_device_io_opener test_device_io_opener.c)
    target_include_directories(test_device_io_opener PRIVATE
        ${CMAKE_SOURCE_DIR}/targets/iems/app
        ${CMAKE_SOURCE_DIR}/targets/dcu/app)
    target_link_libraries(test_device_io_opener PRIVATE edge_app_host_runtime)
endif()
add_edge_test(test_app_quota test_app_quota.c)
target_link_libraries(test_app_quota PRIVATE edge_sqlite_adapters edge_domain_app_governance)
add_edge_test(test_app_tx_crash test_app_tx_crash.c)
target_link_libraries(test_app_tx_crash PRIVATE edge_sqlite_adapters edge_domain_app_governance)

add_edge_test(test_alarm_history_archive test_alarm_history_archive.c)

add_edge_test(test_alarm_history_migration test_alarm_history_migration.c)

add_edge_test(test_snapshot_csv test_snapshot_csv.c)
target_link_libraries(test_snapshot_csv PRIVATE edge_sqlite_adapters)

add_edge_test(test_time_trust test_time_trust.c)
target_link_libraries(test_edge_backup PRIVATE edge_sqlite_adapters)
target_link_libraries(test_app_export PRIVATE edge_sqlite_adapters crypto_backend_test_support)
target_link_libraries(test_alarm_history_archive PRIVATE edge_sqlite_adapters cjson)
target_link_libraries(test_alarm_history_migration PRIVATE edge_sqlite_adapters)
target_link_libraries(test_edge_eapp PRIVATE OpenSSL::Crypto)

add_edge_test(test_app_points test_app_points.c)

add_edge_test(test_point_store test_point_store.c)

# #627 shm point hot path: real server + product ports vs C SDK child.
if(TARGET edge_app_host_runtime)
    add_edge_test(test_app_point_shm test_app_point_shm.c
                  ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c)
    target_include_directories(test_app_point_shm PRIVATE ${CMAKE_SOURCE_DIR}/sdk/c)
    target_link_libraries(test_app_point_shm PRIVATE edge_app_host_runtime cjson)

    # Manual benchmark (not a ctest): JSON/UDS vs shm point hot path.
    add_executable(bench_app_point_hotpath bench_app_point_hotpath.c
                   ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c)
    target_include_directories(bench_app_point_hotpath PRIVATE ${CMAKE_SOURCE_DIR}/sdk/c)
    target_link_libraries(bench_app_point_hotpath PRIVATE edge_app_host_runtime cjson
                          edge_infra edge_common_interface pthread)
endif()
add_edge_test(test_latest_value_port test_latest_value_port.c)
# The concurrency suite must fail on a data race. The shared default is
# already fail-closed (halt_on_error=1:exitcode=66); this entry also drops
# suppress_equal_stacks so duplicate member races stay distinct.
if(ENABLE_TSAN)
    set_tests_properties(test_point_store PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
endif()

add_edge_test(test_registry_snapshot test_registry_snapshot.c)

# Sidecar execution-profile guardrail: wasm (A) and native sidecar (B) through the
# real app-host/runtime/ABI server, plus the launcher payload check when present.
if(TARGET edge_app_host_runtime AND TARGET edge_mgmt AND TARGET app-host AND
   TARGET edge_sqlite_adapters)
    set(_sidecar_env
        "EDGEC_APP_HOST_PATH=$<TARGET_FILE:app-host>"
        "EDGEC_ABI_PROBE_WASM=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/abi_probe.wasm"
        "EDGEC_SIDECAR_PYTHON_ENTRY=${CMAKE_SOURCE_DIR}/examples/sidecar/python/app.py")

    find_program(GO_EXECUTABLE go)
    if(GO_EXECUTABLE)
        file(GLOB_RECURSE _sidecar_go_src
             ${CMAKE_SOURCE_DIR}/examples/sidecar/go/*.go
             ${CMAKE_SOURCE_DIR}/sdk/go/*.go)
        set(_sidecar_go_bin ${CMAKE_CURRENT_BINARY_DIR}/sidecar_entry_go.bin)
        add_custom_command(OUTPUT ${_sidecar_go_bin}
            COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 ${GO_EXECUTABLE} build
                    -mod=readonly -trimpath -buildvcs=false -o ${_sidecar_go_bin} .
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/examples/sidecar/go
            DEPENDS ${_sidecar_go_src}
                    ${CMAKE_SOURCE_DIR}/examples/sidecar/go/go.mod
            COMMENT "Building the Go sidecar guardrail entry")
        add_custom_target(sidecar_entry_go DEPENDS ${_sidecar_go_bin})
        list(APPEND _sidecar_env "EDGEC_SIDECAR_GO_ENTRY=${_sidecar_go_bin}")
    endif()

    find_package(QuickJS QUIET)
    if(QuickJS_FOUND)
        add_executable(sidecar_entry_quickjs
                       ${CMAKE_SOURCE_DIR}/examples/sidecar/quickjs/host.c)
        target_link_libraries(sidecar_entry_quickjs PRIVATE QuickJS::QuickJS)
        find_path(QUICKJS_BUNDLE_INCLUDE quickjs/quickjs.h HINTS ${LOCAL_ROOT}
                  PATH_SUFFIXES include)
        if(QUICKJS_BUNDLE_INCLUDE)
            target_include_directories(sidecar_entry_quickjs SYSTEM PRIVATE
                                       ${QUICKJS_BUNDLE_INCLUDE})
        endif()
        list(APPEND _sidecar_env
             "EDGEC_SIDECAR_QUICKJS_ENTRY=$<TARGET_FILE:sidecar_entry_quickjs>")
    endif()

    add_edge_test(test_sidecar_guardrail test_sidecar_guardrail.c)
    target_link_libraries(test_sidecar_guardrail PRIVATE edge_app_host_runtime
                          edge_sqlite_adapters OpenSSL::Crypto)
    add_dependencies(test_sidecar_guardrail app-host)
    if(TARGET sidecar_entry_go)
        add_dependencies(test_sidecar_guardrail sidecar_entry_go)
    endif()
    if(TARGET sidecar_entry_quickjs)
        add_dependencies(test_sidecar_guardrail sidecar_entry_quickjs)
    endif()
    if(TARGET edgeos-launcher)
        add_dependencies(test_sidecar_guardrail edgeos-launcher)
        list(APPEND _sidecar_env "EDGEC_LAUNCHER_PATH=$<TARGET_FILE:edgeos-launcher>")
        if(TARGET edgeos-launcher-helper)
            add_dependencies(test_sidecar_guardrail edgeos-launcher-helper)
        endif()
    endif()
    set_property(TEST test_sidecar_guardrail APPEND PROPERTY ENVIRONMENT "${_sidecar_env}")
endif()

# EAP-6: signed native reference apps launched through the real launcher.
if(TARGET edge_app_host_runtime AND TARGET edge_mgmt AND TARGET app-host AND
   TARGET edge_sqlite_adapters AND TARGET edgeos-launcher)
    add_executable(ext_ref_driver
        ${CMAKE_SOURCE_DIR}/examples/extension_apps/driver/driver_app.c
        ${CMAKE_SOURCE_DIR}/examples/extension_apps/common/ref_app_common.c
        ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c)
    target_include_directories(ext_ref_driver PRIVATE
        ${CMAKE_SOURCE_DIR}/examples/extension_apps/common
        ${CMAKE_SOURCE_DIR}/sdk/c)
    target_link_libraries(ext_ref_driver PRIVATE cjson)

    add_executable(ext_ref_connector
        ${CMAKE_SOURCE_DIR}/examples/extension_apps/connector/connector_app.c
        ${CMAKE_SOURCE_DIR}/examples/extension_apps/common/ref_app_common.c
        ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c)
    target_include_directories(ext_ref_connector PRIVATE
        ${CMAKE_SOURCE_DIR}/examples/extension_apps/common
        ${CMAKE_SOURCE_DIR}/sdk/c)
    target_link_libraries(ext_ref_connector PRIVATE cjson SQLite::SQLite3)

    add_edge_test(test_extension_app_e2e test_extension_app_e2e.c
                  ${CMAKE_SOURCE_DIR}/targets/iems/app/iems_device_io.c)
    target_link_libraries(test_extension_app_e2e PRIVATE edge_app_host_runtime
                          edge_product_skeleton
                          edge_sqlite_adapters SQLite::SQLite3 cjson OpenSSL::Crypto)
    target_include_directories(test_extension_app_e2e PRIVATE
        ${CMAKE_SOURCE_DIR}/targets/iems/app)
    target_compile_definitions(test_extension_app_e2e PRIVATE
        EDGEC_REF_DRIVER_MANIFEST_PATH="${CMAKE_SOURCE_DIR}/examples/extension_apps/driver/app.yaml"
        EDGEC_REF_CONNECTOR_MANIFEST_PATH="${CMAKE_SOURCE_DIR}/examples/extension_apps/connector/app.yaml")
    add_dependencies(test_extension_app_e2e app-host edgeos-launcher edgeos-launcher-helper ext_ref_driver
                     ext_ref_connector)
    set(_eap6_env
        "EDGEC_REF_DRIVER=$<TARGET_FILE:ext_ref_driver>"
        "EDGEC_REF_CONNECTOR=$<TARGET_FILE:ext_ref_connector>"
        "EDGEC_APP_HOST_PATH=$<TARGET_FILE:app-host>"
        "EDGEC_LAUNCHER_PATH=$<TARGET_FILE:edgeos-launcher>")
    set_property(TEST test_extension_app_e2e APPEND PROPERTY ENVIRONMENT "${_eap6_env}")
    unset(_eap6_env)
endif()

# C-tier guardrail: one shared host process hosting two apps, plus the measured
# shared fault domain. Python-only runner; the example builds its QuickJS host.
if(Python3_EXECUTABLE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME test_shared_tier
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/examples/shared-tier/run_demo.py)
    set_tests_properties(test_shared_tier PROPERTIES LABELS "app_platform")
endif()

add_edge_test(test_stream_dag test_stream_dag.c)

add_edge_test(test_edge_mesh test_edge_mesh.c)

add_edge_test(test_fuzz_iec104 test_fuzz_iec104.c)
	add_edge_test(test_fuzz_dlms_dlt698 test_fuzz_dlms_dlt698.c)

add_edge_test(test_dlms_codec test_dlms_codec.c)

add_edge_test(test_dlms_hdlc test_dlms_hdlc.c)

add_edge_test(test_dlms_security_validation test_dlms_security_validation.c)

add_edge_test(test_dlms_security_iv test_dlms_security_iv.c)
target_link_libraries(test_dlms_security_iv PRIVATE crypto_backend_test_support)

add_edge_test(test_driver_dlms_security test_driver_dlms_security.c)
target_link_libraries(test_driver_dlms_security PRIVATE crypto_backend_test_support)

add_edge_test(test_dlms_set test_dlms_set.c)
target_include_directories(test_dlms_set PRIVATE ${CMAKE_SOURCE_DIR}/components/edge_io/src)

add_edge_test(test_protocol_master_loopback test_protocol_master_loopback.c)


# 3. 执行引擎测试 (Execution Plane)
add_edge_test(test_driver_manager test_driver_manager.c)

add_edge_test(test_io_executor test_io_executor.c)

add_edge_test(test_master_link_lifecycle test_master_link_lifecycle.c)

add_edge_test(test_arbiter_ownership test_arbiter_ownership.c)

add_edge_test(test_driver_dlt645 test_driver_dlt645.c)
# 驱动私有头在 src/ 下（不进公开 include）
target_include_directories(test_driver_dlt645 PRIVATE ${CMAKE_SOURCE_DIR}/components/edge_io/src)

add_edge_test(test_driver_can test_driver_can.c)


add_edge_test(test_dlt698_appconn test_dlt698_appconn.c)
target_include_directories(test_dlt698_appconn PRIVATE ${CMAKE_SOURCE_DIR}/components/edge_io/src)

add_edge_test(test_driver_iec104 test_driver_iec104.c)

add_edge_test(test_driver_v3 test_driver_v3.c)

add_edge_test(test_modbus_v3 test_modbus_v3.c)

add_edge_test(test_modbus_read_desc test_modbus_read_desc.c)

add_edge_test(test_modbus_write_guard test_modbus_write_guard.c)

add_edge_test(test_modbus_write_desc test_modbus_write_desc.c)

add_edge_test(test_fuzz_modbus test_fuzz_modbus.c)

add_edge_test(test_can_j1939_codec test_can_j1939_codec.c)
target_compile_definitions(test_can_j1939_codec PRIVATE
    CAN_J1939_PROFILE_DIR="${CMAKE_SOURCE_DIR}/components/can_j1939_codec/profiles"
    CAN_J1939_CORPUS_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/can_j1939_corpus")

add_edge_test(test_fuzz_can_j1939 test_fuzz_can_j1939.c)
target_compile_definitions(test_fuzz_can_j1939 PRIVATE
    CAN_J1939_PROFILE_DIR="${CMAKE_SOURCE_DIR}/components/can_j1939_codec/profiles"
    CAN_J1939_CORPUS_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/can_j1939_corpus")
add_edge_test(test_bacnet_codec test_bacnet_codec.c)

add_edge_test(test_proto_codec_golden test_proto_codec_golden.c)

if(TARGET edge_opcua_client)
add_edge_test(test_opcua_client test_opcua_client.c)
target_compile_definitions(test_opcua_client PRIVATE
    OPCUA_PROFILE_DIR="${CMAKE_SOURCE_DIR}/components/opcua_client/profiles")
add_edge_test(test_fuzz_opcua_client test_fuzz_opcua_client.c
              ../fuzz/fuzz_opcua_client.c)
if(TARGET open62541::open62541)
add_edge_test(test_opcua_client_interop test_opcua_client_interop.c)
target_link_libraries(test_opcua_client_interop PRIVATE open62541::open62541)
endif()
endif()


add_edge_test(test_io_http test_io_http.c)
target_link_libraries(test_io_http PRIVATE CURL::libcurl)


# 4. 流处理引擎测试 (Compute Plane)
add_edge_test(test_stream_engine test_stream_engine.c)

add_edge_test(test_stream_stage_arena test_stream_stage_arena.c)

add_edge_test(test_stream_batch_ownership test_stream_batch_ownership.c)

add_edge_test(test_stage_factory_extension test_stage_factory_extension.c)
target_link_libraries(test_stage_factory_extension PRIVATE cjson)

add_edge_test(test_stream_bus_port test_stream_bus_port.c)

add_edge_test(test_pipeline_loader test_pipeline_loader.c)

add_edge_test(test_pipeline_hot_reload test_pipeline_hot_reload.c)
target_include_directories(test_pipeline_hot_reload PRIVATE ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/src)

add_edge_test(test_js_engine test_js_engine.c)

add_edge_test(test_sqlite_injection test_sqlite_injection.c)


# 5. 标准算子与算法测试 (Stages & Algos)
add_edge_test(test_linalg test_linalg.c)

set(TEST_DEPS edge_runtime)
add_edge_test(test_algorithm_sum test_algorithm_sum.c)

add_edge_test(test_ekf_soc test_ekf_soc.c)

add_edge_test(test_mpc_dispatcher test_mpc_dispatcher.c)

add_edge_test(test_sparkplug_b test_sparkplug_b.c)

add_edge_test(test_cia402 test_cia402.c
              ${CMAKE_SOURCE_DIR}/infra/drivers/io_drivers/src/driver_cia402.c)

add_edge_test(test_foc_latency test_foc_latency.c)

add_edge_test(test_wavelet_anomaly test_wavelet_anomaly.c)

add_edge_test(test_waveform_comtrade
  test_waveform_comtrade.c
  ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq/waveform_pq.c
  ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq/waveform_comtrade.c)
target_include_directories(test_waveform_comtrade PRIVATE
  ${CMAKE_SOURCE_DIR}/catalog/seeds/waveform-pq)

add_edge_test(test_kinematics test_kinematics.c)

add_edge_test(test_dlt645_codec test_dlt645_codec.c)

add_edge_test(test_ipc_binary_flow_codec test_ipc_binary_flow_codec.c)

add_edge_test(test_ydt1363_codec test_ydt1363_codec.c)

add_edge_test(test_driver_iec101 test_driver_iec101.c)

add_edge_test(test_protocol_bridge test_protocol_bridge.c)

add_edge_test(test_sensor_fusion test_sensor_fusion.c)

add_edge_test(test_notch_filter test_notch_filter.c)

add_edge_test(test_dsp_stage_isolation test_dsp_stage_isolation.c)

add_edge_test(test_vibration_features test_vibration_features.c)


add_edge_test(test_radar_tracker test_radar_tracker.c)

add_edge_test(test_ahrs_quaternion test_ahrs_quaternion.c)

add_edge_test(test_os_port test_os_port.c)

add_edge_test(test_license_engine test_license_engine.c)

add_edge_test(test_ws_binary test_ws_binary.c)

add_edge_test(test_edge_io_protocol_paths test_edge_io_protocol_paths.c)
add_edge_test(test_edge_io_engine_paths test_edge_io_engine_paths.c)

add_edge_test(test_edge_guard test_edge_guard.c)

add_edge_test(test_edge_params_store test_edge_params_store.c)

add_edge_test(test_northbound_restart test_northbound_restart.c)

add_edge_test(test_northbound_snf_online test_northbound_snf_online.c)

add_edge_test(test_northbound_wall_ts test_northbound_wall_ts.c)

add_edge_test(test_snf_resilience test_snf_resilience.c)

add_edge_test(test_snf_delivery_confirm test_snf_delivery_confirm.c)

add_edge_test(test_snf_restart test_snf_restart.c)

add_edge_test(test_snf_quarantine test_snf_quarantine.c)

add_edge_test(test_arbiter_outlier_retry test_arbiter_outlier_retry.c)

add_edge_test(test_wasm_slice_quarantine test_wasm_slice_quarantine.c)

add_edge_test(test_elog_replay test_elog_replay.c)
target_include_directories(test_wasm_slice_quarantine PRIVATE ${CMAKE_SOURCE_DIR}/sdk/c)

add_edge_test(test_pid_antiwindup test_pid_antiwindup.c)

add_edge_test(test_standard_stages_math test_standard_stages_math.c)

add_edge_test(test_stage_create_in test_stage_create_in.c)

add_edge_test(test_stream_engine_industrial test_stream_engine_industrial.c)

add_edge_test(test_stream_engine_timeguard test_stream_engine_timeguard.c)

add_edge_test(test_proc_filter_pid test_proc_filter_pid.c)


# 6. 系统集成测试 (Integration)
add_edge_test(test_integration test_integration.c)

add_edge_test(test_sdk_full_chain test_sdk_full_chain.c)

add_edge_test(test_bus_orchestrator test_bus_orchestrator.c)

add_edge_test(test_edge_api_isolation test_edge_api_isolation.c)

add_edge_test(test_protocol_loopback test_protocol_loopback.c)

add_edge_test(test_omnis_integration test_omnis_integration.c)

add_edge_test(test_dcu test_dcu.c)


# ADR-0011 地址模板：模板写错时主题"看起来正常但不对"，必须可单测
add_edge_test(test_northbound_address test_northbound_address.c)

add_edge_test(test_driver_mqtt_json test_driver_mqtt_json.c)

add_edge_test(test_mqtt_subscribe test_mqtt_subscribe.c)

add_edge_test(test_northbound_downlink test_northbound_downlink.c)

add_edge_test(test_northbound_ipc_topic test_northbound_ipc_topic.c)

add_edge_test(test_northbound_ipc_dispatch test_northbound_ipc_dispatch.c)

add_edge_test(test_northbound_event_driven test_northbound_event_driven.c)

# P4-03c1 回执队列生命周期：start→立即 stop、并发 double-stop、驱动失败、restart
add_edge_test(test_northbound_lifecycle test_northbound_lifecycle.c)


add_edge_test(test_timesync test_timesync.c)

add_edge_test(test_protocol_converter test_protocol_converter.c)

set(TEST_DEPS edge_runtime)
add_edge_test(test_shm_waitset test_shm_waitset.c)



add_edge_test(test_simd_cdd_codec test_simd_cdd_codec.c)

add_edge_test(test_multibus_bridge test_multibus_bridge.c)

add_edge_test(test_stream_sql_dag test_stream_sql_dag.c)


set(TEST_DEPS edge_runtime)
add_edge_test(test_timeseries_compressor test_timeseries_compressor.c)

set(TEST_DEPS edge_runtime)
add_edge_test(test_telemetry_chunks_flash test_telemetry_chunks_flash.c)

set(TEST_DEPS edge_runtime)
# Automated OMG IDL 4.2 compilation target for clean builds
set(IDLC_BIN "${CMAKE_SOURCE_DIR}/.local/linux-x86_64/bin/idlc")
set(IDL_GEN_DIR "${CMAKE_BINARY_DIR}/idl_generated")
file(MAKE_DIRECTORY "${IDL_GEN_DIR}")

set(IDL_FILES
    "${CMAKE_SOURCE_DIR}/contracts/idl/dlt698_objects.idl"
    "${CMAKE_SOURCE_DIR}/contracts/idl/dlms_bluebook_objects.idl"
    "${CMAKE_SOURCE_DIR}/contracts/idl/idis_pack3_objects.idl"
    "${CMAKE_SOURCE_DIR}/contracts/idl/dlms_cosem_objects.idl"
)

set(IDL_GEN_OUTPUTS
    "${IDL_GEN_DIR}/dlt698_objects.h"
    "${IDL_GEN_DIR}/dlt698_objects.c"
    "${IDL_GEN_DIR}/dlms_bluebook_objects.h"
    "${IDL_GEN_DIR}/dlms_bluebook_objects.c"
    "${IDL_GEN_DIR}/idis_pack3_objects.h"
    "${IDL_GEN_DIR}/idis_pack3_objects.c"
    "${IDL_GEN_DIR}/dlms_cosem_objects.h"
    "${IDL_GEN_DIR}/dlms_cosem_objects.c"
)

if(EXISTS "${IDLC_BIN}")
    add_custom_command(
        OUTPUT ${IDL_GEN_OUTPUTS}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${IDL_GEN_DIR}"
        COMMAND "${IDLC_BIN}" -o "${IDL_GEN_DIR}" "${CMAKE_SOURCE_DIR}/contracts/idl/dlt698_objects.idl"
        COMMAND "${IDLC_BIN}" -o "${IDL_GEN_DIR}" "${CMAKE_SOURCE_DIR}/contracts/idl/dlms_bluebook_objects.idl"
        COMMAND "${IDLC_BIN}" -o "${IDL_GEN_DIR}" "${CMAKE_SOURCE_DIR}/contracts/idl/idis_pack3_objects.idl"
        COMMAND "${IDLC_BIN}" -o "${IDL_GEN_DIR}" "${CMAKE_SOURCE_DIR}/contracts/idl/dlms_cosem_objects.idl"
        DEPENDS ${IDL_FILES}
        COMMENT "Compiling OMG IDL 4.2 files using Cyclone DDS idlc compiler..."
    )
    add_custom_target(generate_idls DEPENDS ${IDL_GEN_OUTPUTS})
    add_edge_test(test_idl_generated_serialization test_idl_generated_serialization.c)
    target_include_directories(test_idl_generated_serialization PRIVATE "${IDL_GEN_DIR}")
    add_dependencies(test_idl_generated_serialization generate_idls)
endif()


# AEP-201 基础设施接口抽象测试
add_edge_test(test_infra_interfaces test_infra_interfaces.c)
target_link_libraries(test_infra_interfaces PRIVATE edge_infra)


# AEP-450: Eclipse Cyclone DDS IDL 强类型契约编译闭环与 C CDR 描述符生成测试 (Issue #142)
add_executable(test_dds_idl_codec test_dds_idl_codec.c)
target_include_directories(test_dds_idl_codec PRIVATE
    ${CMAKE_SOURCE_DIR}/contracts/idl/generated
    ${CMAKE_BINARY_DIR}/idl_generated
)
target_link_libraries(test_dds_idl_codec PRIVATE
    cyclonedds
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_dds_idl_codec COMMAND test_dds_idl_codec)


# AEP-454 DDS 现场运维观测与 edge-cli dds 诊断测试
# 该套件 shell out 到 tools/edge-cli 的 `go run`；无 Go 工具链的机器上
# 显式 CTest skip（77）并说明原因，而不是四条误导性的断言失败。
# CI 有 setup-go，仍会真跑。
add_executable(test_dds_cli_diagnostics test_dds_cli_diagnostics.c)
target_link_libraries(test_dds_cli_diagnostics PRIVATE
    cmocka::cmocka
    pthread dl rt m
)
find_program(EDGEC_GO_EXECUTABLE NAMES go)
if(EDGEC_GO_EXECUTABLE)
    target_compile_definitions(test_dds_cli_diagnostics PRIVATE
        EDGEC_GO_EXECUTABLE="${EDGEC_GO_EXECUTABLE}")
else()
    target_compile_definitions(test_dds_cli_diagnostics PRIVATE EDGEC_GO_MISSING=1)
endif()
add_test(NAME test_dds_cli_diagnostics COMMAND test_dds_cli_diagnostics
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(test_dds_cli_diagnostics PROPERTIES SKIP_RETURN_CODE 77)


# AEP-720 确定性任务调度死线监控与熔断器单测


# AEP-716 CPU 核心独占绑定、中断亲和性 (IRQ) 调优与内存锁定 (mlockall) 单测
add_edge_test(test_cpu_affinity test_cpu_affinity.c)


# AEP-718 突发工况事件优先级动态提升 (Priority Boosting) 与退火衰减单测


# AEP-719 多任务协作式调度时间片超限软熔断与降级回调单测









# AEP-612 基于 eBPF 的内核微秒级调度抖动遥测与自适应实时熔断器测试 (Issue #231)


# AEP-613 ISA-95 统一命名空间 (UNS) 与 Sparkplug B / OPC UA 镜像单测
add_edge_test(test_uns_sparkplug_opcua test_uns_sparkplug_opcua.c)


# AEP-609 IEEE 802.1Qbv TAS 与 IEEE 802.1AS TSN 确定性传输单测
add_edge_test(test_tsn_engine test_tsn_engine.c)


# AEP-605 异构多核非对称协同 (AMP/SMP) 与核间零拷贝通信单测

# AEP-604 量化算子融合与无锁模型热插拔单测
set(TEST_DEPS edge_runtime)

# AEP-601 Wasm-NN 共享内存零拷贝沙箱单测

# AEP-603 CDD 多模态张量流水线与 DAG 拓扑单测
add_edge_test(test_cdd_tensor_schema test_cdd_tensor_schema.c)






# ARCH-GOV: 聚合根封装治理单测 (Issue #369, #370)
add_edge_test(test_aggregate_roots_governance test_aggregate_roots_governance.c)


add_executable(test_bus_resilience_recovery test_bus_resilience_recovery.c)
target_include_directories(test_bus_resilience_recovery PRIVATE "${CMAKE_SOURCE_DIR}/infra/core/include")
target_link_libraries(test_bus_resilience_recovery PRIVATE edge_infra)
add_test(NAME test_bus_resilience_recovery COMMAND test_bus_resilience_recovery)


add_executable(test_iec104_type_test_suite test_iec104_type_test_suite.c)
target_link_libraries(test_iec104_type_test_suite PRIVATE -Wl,--start-group edge_codec edge_core edge_linux_platform -Wl,--end-group)
add_test(NAME test_iec104_type_test_suite COMMAND test_iec104_type_test_suite)


add_edge_test(test_protocol_golden_vectors test_protocol_golden_vectors.c)
target_compile_definitions(test_protocol_golden_vectors PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(test_protocol_golden_vectors PRIVATE cjson OpenSSL::Crypto)
set_tests_properties(test_protocol_golden_vectors PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_edge_test(test_tmpdir_helper test_tmpdir_helper.c)


add_executable(test_storage_powercut_resilience test_storage_powercut_resilience.c "${CMAKE_SOURCE_DIR}/tools/fault_injector/storage_powercut_fault_injector.c")
target_include_directories(test_storage_powercut_resilience PRIVATE "${CMAKE_SOURCE_DIR}/tools/fault_injector")
target_link_libraries(test_storage_powercut_resilience PRIVATE SQLite::SQLite3)
add_test(NAME test_storage_powercut_resilience COMMAND test_storage_powercut_resilience)


add_executable(test_soak_memory_convergence test_soak_memory_convergence.c)
target_include_directories(test_soak_memory_convergence PRIVATE
    ${CMAKE_SOURCE_DIR}/tests/support
    ${CMAKE_SOURCE_DIR}/components/data_plane/point_store/include
    ${CMAKE_SOURCE_DIR}/infra/datahub_bridges/include)
target_link_libraries(test_soak_memory_convergence PRIVATE edge_core edge_point_store edge_datahub_bridges edge_linux_platform)
add_test(NAME test_soak_memory_convergence COMMAND test_soak_memory_convergence)


add_executable(test_sdk_conformance test_sdk_conformance.c "${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c")
target_include_directories(test_sdk_conformance PRIVATE "${CMAKE_SOURCE_DIR}/sdk/c")
target_compile_definitions(test_sdk_conformance PRIVATE EDGEC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(test_sdk_conformance PRIVATE cjson pthread edge_common_interface)
add_test(NAME test_sdk_conformance COMMAND test_sdk_conformance
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
add_executable(test_sdk_reactor test_sdk_reactor.c
               "${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c"
               "${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk_uv.c")
target_include_directories(test_sdk_reactor PRIVATE "${CMAKE_SOURCE_DIR}/sdk/c")
target_link_libraries(test_sdk_reactor PRIVATE edge_common_interface libuv::uv_a pthread dl rt m)
add_test(NAME test_sdk_reactor COMMAND test_sdk_reactor)
add_test(NAME test_sdk_generated
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/gen_sdk.py
                 --root ${CMAKE_SOURCE_DIR} --check)

foreach(t
    test_dcu_mutex_marathon
    test_dcu_topology_phase_id
    test_bus_resilience_recovery
    test_iec104_type_test_suite
    test_storage_powercut_resilience
    test_soak_memory_convergence
    test_sdk_conformance
    test_sdk_reactor
)
    if(NOT TARGET ${t})
        continue()
    endif()
    set_tests_properties(${t} PROPERTIES TIMEOUT 180)
    if(ENABLE_ASAN)
        set_tests_properties(${t} PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1")
    endif()
    if(ENABLE_TSAN)
        set_tests_properties(${t} PROPERTIES ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
    endif()
    if(ENABLE_UBSAN)
        set_tests_properties(${t} PROPERTIES ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
    endif()
endforeach()

add_edge_test(test_iec_cp56time test_iec_cp56time.c)

# Pure domain contexts: link only the domain library (no infra/uv/sqlite).
if(TARGET edge_domain_common)
    add_executable(test_domain_common test_domain_common.c)
    target_link_libraries(test_domain_common PRIVATE edge_domain_common cmocka::cmocka)
    add_test(NAME test_domain_common COMMAND test_domain_common)
endif()
if(TARGET edge_domain_dcu_grid)
    add_executable(test_domain_dcu_grid test_domain_dcu_grid.c)
    target_link_libraries(test_domain_dcu_grid PRIVATE edge_domain_dcu_grid cmocka::cmocka m)
    add_test(NAME test_domain_dcu_grid COMMAND test_domain_dcu_grid)
endif()
if(TARGET edge_domain_iems_ess)
    add_executable(test_domain_iems_ess test_domain_iems_ess.c)
    target_link_libraries(test_domain_iems_ess PRIVATE edge_domain_iems_ess cmocka::cmocka m)
    add_test(NAME test_domain_iems_ess COMMAND test_domain_iems_ess)
endif()
if(TARGET edge_domain_app_governance)
    add_executable(test_domain_app_governance test_domain_app_governance.c)
    target_link_libraries(test_domain_app_governance PRIVATE edge_domain_app_governance cmocka::cmocka pthread)
    add_test(NAME test_domain_app_governance COMMAND test_domain_app_governance)
endif()

add_edge_test(test_launcher_helper_request test_launcher_helper_request.c
              ../targets/edgeos-launcher/helper_request.c
              ../infra/platform/src/edge_launcher_spec.c)
target_include_directories(test_launcher_helper_request PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_app_host/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher)

add_edge_test(test_launcher_helper_protocol test_launcher_helper_protocol.c
              ../targets/edgeos-launcher/helper_request.c
              ../infra/platform/src/edge_launcher_spec.c)
target_include_directories(test_launcher_helper_protocol PRIVATE
    ${CMAKE_SOURCE_DIR}/components/edge_app_host/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/targets/edgeos-launcher)
if(TARGET edgeos-launcher-helper)
    add_dependencies(test_launcher_helper_protocol edgeos-launcher-helper)
    set_property(TEST test_launcher_helper_protocol APPEND PROPERTY
        ENVIRONMENT "EDGEC_LAUNCHER_HELPER_PATH=$<TARGET_FILE:edgeos-launcher-helper>")
endif()
