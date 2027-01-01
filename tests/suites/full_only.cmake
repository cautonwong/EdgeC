# tests/suites/full_only.cmake (generated split of tests/CMakeLists.txt)

# Embedded QuickJS script host unit suite (the product app-host tests cover the
# signed script execution path; this suite lives in the all-product suite).
set(TEST_DEPS edge_script_eapp_host)
add_edge_test(test_script_eapp_host test_script_eapp_host.c)

add_edge_test(test_acl_resolver test_acl_resolver.c)

add_edge_test(test_edge_eapp_build test_edge_eapp_build.c)
target_link_libraries(test_edge_eapp_build PRIVATE OpenSSL::Crypto)
add_test(NAME test_edgeos_pack_cli
         COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_edgeos_pack_cli.sh
                 $<TARGET_FILE:edgeos-pack>)

add_edge_test(test_rest_uds test_rest_uds.c)
set_property(TEST test_rest_uds APPEND PROPERTY
    ENVIRONMENT "EDGEC_APPCTL_PATH=$<TARGET_FILE:appctl>")

# B2: raw-I/O completion bridge lifetime (submit failure, late callback after
# server stop, owner-only completion). The wrap captures the in-flight callback.
add_edge_test(test_rest_raw_bridge test_rest_raw_bridge.c)
target_include_directories(test_rest_raw_bridge PRIVATE
    ${CMAKE_SOURCE_DIR}/infra/uds_rpc/src)
target_link_options(test_rest_raw_bridge PRIVATE -Wl,--wrap=edge_api_raw_io_ex)





# AEP-403 二开驱动与算法范例集成单测
add_executable(test_examples_integration test_examples_integration.c)
target_link_libraries(test_examples_integration PRIVATE -Wl,--start-group
    custom_inverter_driver
    custom_soc_filter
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
add_test(NAME test_examples_integration COMMAND test_examples_integration)


# AEP-452 Cyclone DDS 节点动态自发现、Liveliness 监听与分布式拓扑自愈测试
add_executable(test_dds_discovery_liveliness test_dds_discovery_liveliness.c)
target_include_directories(test_dds_discovery_liveliness PRIVATE
    ${CMAKE_SOURCE_DIR}/infra/datahub_bridges/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
)
target_link_libraries(test_dds_discovery_liveliness PRIVATE -Wl,--start-group
    edge_infra
    edge_io
    edge_stream
    edge_core
    edge_datahub_bridges
    edge_runtime
    edge_linux_platform -Wl,--end-group
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_dds_discovery_liveliness COMMAND test_dds_discovery_liveliness)


# AEP-751 组合根 (Composition Root) 与消费者定义接口 (Consumer-Defined Ports) 测试 (Issue #336)
add_executable(test_composition_root test_composition_root.c)
target_include_directories(test_composition_root PRIVATE
    ${CMAKE_SOURCE_DIR}/targets/common/assembly/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
)
target_link_libraries(test_composition_root PRIVATE -Wl,--start-group edge_bootstrap
    edge_core
    edge_runtime
    edge_infra
    cmocka::cmocka
    pthread dl rt m edge_linux_platform -Wl,--end-group)
add_test(NAME test_composition_root COMMAND test_composition_root)

# AEP-792 架构质量守卫与反驳测试 (Testing the Gates) (Issue #337)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME test_ci_architecture_guards
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/ci/scripts/run_guard_selftest.py
)

# P1-03b device/port config converter: golden bytes, determinism, fixture cases.
add_test(NAME test_config_convert
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_config_convert.py
)
set_tests_properties(test_config_convert PROPERTIES TIMEOUT 120)


# AEP-723 ~ AEP-730 构网型虚拟同步发电机 (VSG) 控制算法单测


# AEP-607 VSG 构网型虚拟同步机与 FFR 快速调频单测

# AEP-752 调用方提供内存 (Caller-Allocated Storage) 与不透明指针物理封装架构单测 (Issue #340)
add_executable(test_caller_allocated_storage test_caller_allocated_storage.c)
target_include_directories(test_caller_allocated_storage PRIVATE
    ${CMAKE_SOURCE_DIR}/targets/common/assembly/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/edge_north/include
)
target_link_libraries(test_caller_allocated_storage PRIVATE -Wl,--start-group
    edge_bootstrap
    edge_runtime
    edge_stream
    edge_core
    edge_infra
    edge_io
    edge_codec
    iems_app_lib
    edge_linux_platform -Wl,--end-group
    cmocka::cmocka
    libuv::uv_a
    pthread dl rt m)
add_test(NAME test_caller_allocated_storage COMMAND test_caller_allocated_storage)
# 单线程用例：sqlite 内部两把互斥锁在同一线程交替获取，TSAN 报的锁序反转
# 构不成死锁（没有第二个线程）；用 tsan.supp 只抑制 SQLite 的
# pthreadMutexEnter 包装，其余 race 仍按 halt_on_error=1 失败。
if(ENABLE_TSAN)
    set_tests_properties(test_caller_allocated_storage PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
endif()

# TAIQU-001 台区算法包 (.eapp/可选组件, 不进产品二进制): 定点不平衡/线损/异常用电
add_executable(test_taiqu_algo test_taiqu_algo.c)
target_link_libraries(test_taiqu_algo PRIVATE
    taiqu_algo
    edge_common_interface
    cmocka::cmocka
    pthread dl rt m)
add_test(NAME test_taiqu_algo COMMAND test_taiqu_algo)
set_tests_properties(test_taiqu_algo PROPERTIES TIMEOUT 180)

# Full-build privileged E2E: needs tools/appctl and tools/edgeos-pack,
# which are not part of a single-product closure (CI runs it separately).
add_test(NAME app_platform_e2e COMMAND ${Python3_EXECUTABLE}
         ${CMAKE_CURRENT_SOURCE_DIR}/e2e/app_platform_e2e.py --build ${CMAKE_BINARY_DIR})
set_tests_properties(app_platform_e2e PROPERTIES TIMEOUT 180
    SKIP_RETURN_CODE 77
    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1")
