# EdgeOS DCU 编译配置 (自治解耦重构版 - No Contract Compiler PoC)

set(PROD_NAME dcu)

# 1. 声明集中器专属业务自治静态库
add_library(dcu_app_lib STATIC
    dcu_inventory.c
    dcu_poller.c
    dcu_bus_source.c
    dcu_storage.c
    dcu_task_store.c
    dcu_scheme_store.c
    dcu_report_scheme_store.c
    dcu_698_rules.c
    dcu_rule_store.c
    dcu_698_object_model.c
    dcu_comm_info.c
    dcu_698_class_acq.c
    dcu_698_class_event.c
    dcu_698_class_control.c
    dcu_698_devmgr.c
    dcu_698_file.c
    dcu_698_axdr.c
    dcu_698_file_axdr.c
    dcu_698_scheme_axdr.c
    dcu_698_param.c
    dcu_clock_port.c
    dcu_runtime_self_exit.c
    dcu_698_appconn.c
    dcu_698_var.c
    dcu_698_record.c
    dcu_698_freeze.c
    dcu_698_freeze_cfg.c
    dcu_698_stat.c
    dcu_698_demand.c
    dcu_698_harmonic.c
    dcu_power_quality.c
    dcu_698_group.c
    dcu_698_group_axdr.c
    dcu_698_comm.c
    dcu_698_report.c
    dcu_router.c
    dcu_north_source.c
    dcu_security.c
    dcu_discovery.c
    dcu_event_monitor.c
    dcu_topology_lineloss.c
    dcu_load_control.c
    dcu_outage_detector.c
    dcu_698_outage_bridge.c
    dcu_vertical_tasks.c
    dcu_horizontal_tasks.c
    dcu_soe_event_engine.c
    dcu_peripheral_telecontrol.c
    dcu_data_fusion_engine.c
    dcu_dlt698_mgmt_engine.c
    dcu_app_daemon.c
    dcu_twin_source.c
    dcu_topology_phase_id.c
    dcu_driver_adapter.c
    dcu_relay_map.c
    dcu_node.c
    dcu_north_adapter.c
    dcu_bus_adapter.c
    dcu_pipeline_adapter.c
    dcu_heartbeat.c
    dcu_product_profile.c
)




# 2. 自治库头文件依赖关系 (已彻底移除 generated 契约目录)
target_include_directories(dcu_app_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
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
add_executable(${PROD_NAME} main.c dcu_management.c)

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
