find_package(PahoMQTT REQUIRED)
# cmd/iems/CMakeLists.txt

set(PROD_NAME iems)

# 厂商语义 vtable 框架：只依赖消费者定义的 tag I/O 端口
add_library(iems_vendor STATIC
    app/vendor/iems_vendor_semantics.c
    app/vendor/iems_vendor_pcs_a.c
    app/vendor/iems_vendor_pcs_b.c
    app/vendor/iems_vendor_nonpcs.c
)
target_include_directories(iems_vendor PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/app/vendor)

# P1-02 点位模型骨架：点键槽位校验与已知名表，静态、无动态分配
add_library(iems_points STATIC
    app/points/iems_point_model.c
)
target_include_directories(iems_points PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/app/points)

add_library(iems_app_lib STATIC
    app/iems_node.c
    app/config_load.c
    app/assembly.c
    app/iems_app.c
    app/iems_app_lifecycle.c
    app/iems_app_observe.c
    app/iems_health_monitor.c
    app/iems_pcs_settings.c
    app/iems_lc_user_cfg.c
    app/iems_wal_start.c
    app/iems_app_manager_adapter.c
    app/iems_control_port.c
    app/iems_control_points.c
    app/iems_mcp_session.c
    app/iems_app_runtime.c
    app/iems_app_host_ports.c
    app/iems_device_io.c
    app/iems_pressure_adapter.c
    app/iems_execution_adapter.c
    app/iems_capability_state.c
    app/iems_capability_launch.c
    app/iems_north_adapter.c
    app/iems_driver_adapter.c
    app/iems_microgrid_coordinator.c
    app/iems_coordinator_settings.c
    app/iems_coordinator_strategies.c
    app/iems_soc_keep_cfg.c
    app/iems_strategy_priority.c
    app/iems_strategy_priority_cfg.c
    app/iems_strategy_group.c
    app/iems_pf_decision.c
    app/iems_strategy_exec.c
    app/iems_strategy_exec_io.c
    app/iems_pf_gain.c
    app/iems_pf_command.c
    app/iems_pf_alloc.c
    app/iems_pf_dispatch.c
    app/iems_pf_safety.c
    app/iems_pf_safety_loop.c
    app/iems_pf_fault.c
    app/iems_pf_overshoot.c
    app/iems_pf_gate.c
    app/iems_pf_cycle.c
    app/iems_pf_core.c
    app/iems_pf_strategy.c
    app/iems_ev_overload.c
    app/iems_ev_trigger.c
    app/iems_ev_active.c
    app/iems_ev_alloc_fcfs.c
    app/iems_ev_alloc_avg.c
    app/iems_ev_alloc_base.c    app/iems_ev_phase.c
    app/iems_ev_strategy.c
    app/iems_ev_setpoints.c
    app/iems_ev_alloc_follow_need.c
    app/iems_ev_alloc_plan.c
    app/iems_ev_run.c
    app/iems_ev_hub_piles.c
    app/iems_ev_hub_step.c
    app/iems_strategy_host.c
    app/iems_strategy_host_cfg.c
    app/iems_strategy_samples.c
    app/iems_ev_input_port.c
    app/iems_sample_filter.c
    app/iems_bess_expansion_power.c
    app/iems_bess_cycle.c
    app/iems_commissioning_tool.c
    app/iems_alarm_registry.c
    app/iems_alarm_catalog.c
    app/iems_alarm_state.c
    app/iems_alarm_evaluator.c
    app/iems_alarm_management.c
    app/iems_config_loader.c app/iems_config_document.c app/iems_config_attach.c app/iems_template_catalog.c
    app/iems_site_config.c
    app/iems_control_loop.c
    app/iems_bmser_ipc.c
    app/iems_task_loader.c
    app/iems_poll_scheduler.c
    app/iems_southbound_adapter.c
    app/iems_tcp_link.c
    app/iems_internal_bus_adapter.c
    app/iems_ui_channel.c
    app/iems_north_listener.c
    app/iems_north_transport.c
    app/iems_opcua_service.c
    app/vendor/iems_vendor_control.c
    mappings/iems_product_profile.c
)






target_include_directories(iems_app_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/app
    ${CMAKE_CURRENT_SOURCE_DIR}/mappings
    ${CMAKE_CURRENT_SOURCE_DIR}/generated
    ${CMAKE_SOURCE_DIR}/targets/common/assembly/include
    ${CMAKE_SOURCE_DIR}/targets/common/include
    ${CMAKE_SOURCE_DIR}/targets/common/app_platform/include
    ${CMAKE_SOURCE_DIR}/infra/mcp_industry/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/src
    ${CMAKE_SOURCE_DIR}/infra/uds_rpc/include
    ${CMAKE_SOURCE_DIR}/components/edge_north/include
    ${CMAKE_SOURCE_DIR}/infra/drivers/mqtt_transport/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/point_store/include
)

target_link_libraries(iems_app_lib PUBLIC
    edge_domain_common
    edge_domain_iems_ess
    edge_domain_app_governance
    cjson
    edge_bootstrap
    edge_io
    edge_io_drivers
    edge_api
    edge_rest_api
    edge_north
    mqtt_transport
    edge_iec104_transport
    edge_core
    edge_codec
    edge_modbus_codec
    edge_stream
    edge_infra
    edge_infra_security
    edge_runtime
    edge_mgmt
    edge_app_host_runtime
    edge_app_platform_common
    edge_product_skeleton
    edge_sqlite_adapters
    edge_opcua_history_sqlite
    edge_linux_platform
    iems_points
    iems_vendor
)

# W2-07: the Modbus point table is single-sourced from
# mappings/iems_modbus_mapping.yaml; hx regenerates/verifies the checked-in
# .rodata header the driver consumes. Only x86_64 hosts carry the pinned hx.
set(IEMS_MODBUS_YAML ${CMAKE_CURRENT_SOURCE_DIR}/mappings/iems_modbus_mapping.yaml)
set(IEMS_MODBUS_GEN ${CMAKE_CURRENT_SOURCE_DIR}/generated)
set(IEMS_MODBUS_HX ${CMAKE_SOURCE_DIR}/.local/linux-x86_64/bin/hx)
if(EXISTS ${IEMS_MODBUS_HX} AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64")
    set(IEMS_MODBUS_STAMP ${CMAKE_BINARY_DIR}/iems_modbus_mapping.stamp)
    add_custom_command(
        OUTPUT ${IEMS_MODBUS_STAMP}
        COMMAND ${IEMS_MODBUS_HX} schema validate ${IEMS_MODBUS_YAML}
        COMMAND ${IEMS_MODBUS_HX} schema verify ${IEMS_MODBUS_YAML} -o ${IEMS_MODBUS_GEN}
                --strict-stale
        COMMAND ${CMAKE_COMMAND} -E touch ${IEMS_MODBUS_STAMP}
        DEPENDS ${IEMS_MODBUS_YAML} ${IEMS_MODBUS_GEN}/iems_modbus_mapping_gen.h
        COMMENT "Verify iems_modbus_mapping.yaml against the generated .rodata header"
        VERBATIM)
    add_custom_target(iems_modbus_mapping_check DEPENDS ${IEMS_MODBUS_STAMP})
    add_dependencies(iems_app_lib iems_modbus_mapping_check)
endif()

add_executable(iems app/main.c)
set_target_properties(iems PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/products/iems/bin"
)
target_link_libraries(iems PRIVATE 
    -Wl,--start-group
    iems_app_lib
    edge_bootstrap
    edge_infra
    edge_infra_security
    edge_mgmt
    edge_io
    edge_rest_api
    edge_north
    edge_stream
    edge_runtime
    edge_core
    edge_codec
    edge_modbus_codec
    SQLite::SQLite3
    PahoMQTT::PahoMQTT
    -Wl,--end-group
)
install(TARGETS iems DESTINATION bin)

add_executable(iems-cli app/iems_cli.c)
set_target_properties(iems-cli PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/products/iems/bin"
)
target_link_libraries(iems-cli PRIVATE
    -Wl,--start-group
    iems_app_lib
    edge_bootstrap
    edge_mcp
    edge_mcp_industry
    edge_infra
    edge_mgmt
    edge_infra_security
    edge_io
    edge_rest_api
    edge_north
    edge_stream
    edge_runtime
    edge_core
    edge_codec
    edge_modbus_codec
    SQLite::SQLite3
    PahoMQTT::PahoMQTT
    -Wl,--end-group
)
install(TARGETS iems-cli DESTINATION bin)

if(ENABLE_WEB_BUILD)
    add_web_product(iems "${CMAKE_SOURCE_DIR}/web/products/iems")
    add_dependencies(iems web_ui_iems)
endif()


