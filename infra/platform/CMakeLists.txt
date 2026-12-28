find_package(PahoMQTT REQUIRED)
find_package(CURL REQUIRED)
add_library(edge_linux_platform STATIC
    src/io_executor_linux.c
    src/edge_tsn_engine.c
    src/edge_bsp_hal.c
    src/edge_launcher_client.c
    src/edge_cpu_affinity.c
    src/edge_launcher_spec.c
    src/edge_app_data.c
    src/edge_app_package_store.c
    src/edge_sd_notify.c
    src/edge_atomic_write.c
    src/edge_product_config.c
    src/thread_port_uv.c
    src/edge_log_zlog.c
    src/edge_uds_security.c
    src/edge_flash_health.c
)

target_include_directories(edge_linux_platform PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/src
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_app_host/include
    ${CMAKE_SOURCE_DIR}/foundation/include
)

target_link_libraries(edge_linux_platform PUBLIC
    edge_core
    edge_log
    edge_netbuf
    edge_foundation
)
target_link_libraries(edge_linux_platform PRIVATE libuv::uv_a zlog::zlog CURL::libcurl PahoMQTT::PahoMQTT cjson)
