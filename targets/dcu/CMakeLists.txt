# EdgeOS DCU 编译配置 (自治解耦重构版 - No Contract Compiler PoC)

set(PROD_NAME dcu)

# 1. 声明集中器专属业务自治静态库
add_library(dcu_app_lib STATIC
    app/dcu_inventory.c
    app/dcu_poller.c
    app/dcu_bus_source.c
    app/dcu_storage.c
    app/dcu_task_store.c
    app/dcu_scheme_store.c
    app/dcu_report_scheme_store.c
    app/dcu_698_rules.c
    app/dcu_rule_store.c
    mappings/dcu_698_object_model.c
    app/dcu_comm_info.c
    app/dcu_698_class_acq.c
    app/dcu_698_class_event.c
    app/dcu_698_class_control.c
    app/dcu_698_devmgr.c
    app/dcu_698_file.c
    app/dcu_698_axdr.c
    app/dcu_698_file_axdr.c
    app/dcu_698_scheme_axdr.c
    app/dcu_698_param.c
    app/dcu_clock_port.c
    app/dcu_runtime_self_exit.c
    app/dcu_698_appconn.c
    app/dcu_698_var.c
    app/dcu_698_record.c
    app/dcu_698_freeze.c
    app/dcu_698_freeze_cfg.c
    app/dcu_698_stat.c
    app/dcu_698_demand.c
    app/dcu_698_harmonic.c
    app/dcu_power_quality.c
    app/dcu_698_group.c
    app/dcu_698_group_axdr.c
    app/dcu_698_comm.c
    app/dcu_698_report.c
    app/dcu_router.c
    app/dcu_north_source.c
    app/dcu_security.c
    app/dcu_discovery.c
    app/dcu_event_monitor.c
    app/dcu_topology_lineloss.c
    app/dcu_load_control.c
    app/dcu_outage_detector.c
    app/dcu_698_outage_bridge.c
    app/dcu_vertical_tasks.c
    app/dcu_horizontal_tasks.c
    app/dcu_soe_event_engine.c
    app/dcu_peripheral_telecontrol.c
    app/dcu_data_fusion_engine.c
    app/dcu_dlt698_mgmt_engine.c
    app/dcu_app_daemon.c
    app/dcu_twin_source.c
    app/dcu_topology_phase_id.c
    app/dcu_driver_adapter.c
    app/dcu_relay_map.c
    app/dcu_node.c
    app/dcu_north_adapter.c
    app/dcu_bus_adapter.c
    app/dcu_pipeline_adapter.c
    app/dcu_heartbeat.c
    mappings/dcu_product_profile.c
)




# 2. 自治库头文件依赖关系 (已彻底移除 generated 契约目录)
target_include_directories(dcu_app_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/app
    ${CMAKE_CURRENT_SOURCE_DIR}/mappings
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/modules/edge_bootstrap/include
    ${CMAKE_SOURCE_DIR}/modules/edge_io/include
    ${CMAKE_SOURCE_DIR}/modules/edge_north/include
    ${CMAKE_SOURCE_DIR}/adapters/mqtt_transport/include
    ${CMAKE_SOURCE_DIR}/modules/edge_stream/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
    ${CMAKE_SOURCE_DIR}/modules/edge_point_store/include
)

# 3. 自治库链接外部依赖
target_link_libraries(dcu_app_lib PUBLIC
    edge_bootstrap
    edge_io
    edge_io_drivers
    edge_api
    edge_north
    mqtt_transport
    edge_stream
    edge_linux_platform
    edge_core
    edge_codec
    edge_ai
    edge_runtime
    edge_infra
    SQLite::SQLite3
    libuv::uv_a
)

# 4. 创建最终可执行应用程序
add_executable(${PROD_NAME} app/main.c app/dcu_management.c)

# 输出路径标准化
set_target_properties(${PROD_NAME} PROPERTIES 
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/products/${PROD_NAME}/bin"
)

target_include_directories(${PROD_NAME} PRIVATE 
    ${CMAKE_SOURCE_DIR}/include
)

# 5. 链接自治库与基础运行时库
target_link_libraries(${PROD_NAME} PRIVATE 
    dcu_app_lib
    edge_rest_api
    edge_common_interface
    cjson
    pthread dl rt m
)

# 6. WebUI（Core + DCU Pack）：Registry 在 npm build 里生成，产物落到
#    <build>/products/dcu/www 并随安装进入 www/dcu
if(ENABLE_WEB_BUILD)
    add_web_product(dcu "${CMAKE_SOURCE_DIR}/web/products/dcu")
    add_dependencies(${PROD_NAME} web_ui_dcu)
endif()

# 7. 安装配置
install_edge_product(${PROD_NAME})
