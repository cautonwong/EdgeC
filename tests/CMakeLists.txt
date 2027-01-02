cmake_minimum_required(VERSION 3.10)
project(EdgeC_Tests C)

find_package(OpenSSL REQUIRED)
# test_io_http links CURL::libcurl directly; the rest of the suite gets CURL
# transitively through edge_north.
find_package(CURL REQUIRED)

include_directories(${CMAKE_SOURCE_DIR}/components/edge_core/src)
include_directories(${CMAKE_SOURCE_DIR}/domain/common/include)
include_directories(${CMAKE_SOURCE_DIR}/domain/dcu_grid/include)
include_directories(${CMAKE_SOURCE_DIR}/targets/dcu/generated)
include_directories(${CMAKE_SOURCE_DIR}/domain/iems_ess/include)
include_directories(${CMAKE_SOURCE_DIR}/domain/app_governance/include)
include_directories(${CMAKE_SOURCE_DIR}/infra/drivers/io_drivers/src)
include_directories(${CMAKE_SOURCE_DIR}/components/edge_north/include)
include_directories(${CMAKE_SOURCE_DIR}/infra/drivers/mqtt_transport/include)
include_directories(${CMAKE_SOURCE_DIR}/infra/datahub_bridges/include)
if(TARGET edge_mcp_industry)
    include_directories(${CMAKE_SOURCE_DIR}/infra/mcp_industry/include)
endif()
if(TARGET edge_rest_api)
    include_directories(${CMAKE_SOURCE_DIR}/infra/uds_rpc/include)
endif()

# Tests written against the full product set may cite module libraries outside a
# single-product closure. Substitute an empty interface target so the link
# follows the declared closure; a test that truly uses the missing symbols still
# fails at link time.

# Strong override of the launcher env-bypass weak gate. Object files are always
# linked, so the strong definition wins over the weak one in edge_common_interface.
add_library(edge_test_launcher_bypass OBJECT support/launcher_bypass_test.c)

# 统一测试构建宏。单产品构建只链接该产品闭包里已定义的 target；没有的
# target（兄弟产品库、未纳入闭包的模块）跳过，测试源码若真依赖它会在链接期红。
macro(add_edge_test TEST_NAME)
    add_executable(${TEST_NAME} ${ARGN})
    target_sources(${TEST_NAME} PRIVATE $<TARGET_OBJECTS:edge_test_launcher_bypass>)
    if(NOT DEFINED TEST_DEPS)
        set(TEST_DEPS edge_runtime)
    endif()
    set(EDGE_TEST_GROUP "")
    foreach(dep
        edge_infra
        edge_infra_security
        edge_io
        edge_io_drivers
        edge_api
        edge_rest_api
        edge_north
        mqtt_transport
        edge_stream
        edge_core
        edge_mgmt
        edge_bootstrap
        edge_linux_platform
        edge_codec
        edge_dlt698_codec
        edge_dlms_cosem_codec
        edge_modbus_codec
        edge_can_j1939_codec
        edge_bacnet_codec
        edge_opcua_client
        edge_point_store
        ${TEST_DEPS}
        iems_app_lib
        dcu_app_lib
        edge_app_host_runtime
    )
        if(TARGET ${dep})
            list(APPEND EDGE_TEST_GROUP ${dep})
        endif()
    endforeach()
    target_link_libraries(${TEST_NAME} PRIVATE
        -Wl,--start-group
        ${EDGE_TEST_GROUP}
        -Wl,--end-group
        edge_common_interface
        cmocka::cmocka
        pthread dl rt m
    )
    unset(TEST_DEPS)
    target_include_directories(${TEST_NAME} PRIVATE
        ${CMAKE_SOURCE_DIR}/components/edge_core/src
        ${CMAKE_SOURCE_DIR}/components/edge_io/src
        ${CMAKE_SOURCE_DIR}/tests/support)
    add_test(NAME ${TEST_NAME} COMMAND ${TEST_NAME})
    set_tests_properties(${TEST_NAME} PROPERTIES TIMEOUT 180)
    # W1-03: every C test process can assemble an iems app, which now binds the
    # local management UDS. Give each test its own writable path; a production
    # deployment provisions /run/edgec instead.
    set(EDGE_TEST_ENV "EDGE_UDS_SOCK=/tmp/edgec_test_${TEST_NAME}.sock")
    if(ENABLE_ASAN)
        list(APPEND EDGE_TEST_ENV "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1")
    endif()
    if(ENABLE_TSAN)
        list(APPEND EDGE_TEST_ENV "TSAN_OPTIONS=halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
    endif()
    if(ENABLE_UBSAN)
        list(APPEND EDGE_TEST_ENV "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
    endif()
    set_tests_properties(${TEST_NAME} PROPERTIES ENVIRONMENT "${EDGE_TEST_ENV}")
    unset(EDGE_TEST_ENV)
endmacro()

# Shared AES-256-GCM backend for tests that exercise the encrypted secret store.
add_library(crypto_backend_test_support STATIC crypto_backend_test_support.c)
target_link_libraries(crypto_backend_test_support PUBLIC edge_crypto OpenSSL::Crypto)

configure_file(${CMAKE_CURRENT_SOURCE_DIR}/CTestCustom.cmake.in ${CMAKE_BINARY_DIR}/CTestCustom.cmake)
set(MEMORYCHECK_SUPPRESSIONS_FILE "${CMAKE_SOURCE_DIR}/valgrind.supp" CACHE FILEPATH "Valgrind suppressions file")

# Full build: every suite. Single-product: product suite + shared core tests
# whose module libraries are in that product's closure. The closure comes from
# products/<p>/product.yaml (EDGEC_PRODUCT_MODULE_DIRS), so adding/removing a
# component moves its suites with it. The product suite is chosen by the
# product name: DCU and IEMS now share edge_app_host/edge_mcp, so a component
# probe cannot tell the products apart (it pulled the IEMS suite into DCU).
if(NOT EDGEC_PRODUCT)
    include(suites/all.cmake)
elseif(EDGEC_PRODUCT STREQUAL "iems")
    include(suites/core.cmake)
    include(suites/iems.cmake)
    include(suites/mcp.cmake)
elseif(EDGEC_PRODUCT STREQUAL "ftu" OR EDGEC_PRODUCT STREQUAL "dtu")
    # The unified FTU/DTU closure carries none of the DCU/IEMS test modules.
    include(suites/dist_terminal.cmake)
elseif(EDGEC_PRODUCT STREQUAL "dcu")
    include(suites/core.cmake)
    include(suites/dcu.cmake)
else()
    # Scaffolded/new product: shared core suite only, until it grows its own
    # suites/<product>.cmake. Falling through to the DCU suite here made
    # every new target unconfigurable.
    include(suites/core.cmake)
endif()

# Coverage anchor: a static archive only contributes .gcda for the members that
# a test actually pulls in. Whole-archive every foundation library into one
# always-run test so all instrumented foundation TUs emit .gcda.
if((COVERAGE OR ENABLE_COVERAGE) AND TARGET test_version)
    target_link_options(test_version PRIVATE
        "-Wl,--whole-archive"
        "$<TARGET_FILE:edge_foundation>"
        "$<TARGET_FILE:edge_codec>"
        "$<TARGET_FILE:edge_dlt698_codec>"
        "$<TARGET_FILE:edge_dlms_cosem_codec>"
        "$<TARGET_FILE:edge_modbus_codec>"
        "$<TARGET_FILE:edge_math>"
        "$<TARGET_FILE:edge_log>"
        "$<TARGET_FILE:edge_netbuf>"
        "$<TARGET_FILE:edge_crypto>"
        "-Wl,--no-whole-archive")
endif()

# Plain add_test() targets must get the same sanitizer policy as add_edge_test().
# Append so per-test ENVIRONMENT values (EDGEC_APPCTL_PATH, EDGEC_APP_HOST_PATH,
# EDGEC_ABI_PROBE_WASM) survive the ASAN pass.
if(ENABLE_ASAN)
    get_property(_edge_all_tests DIRECTORY PROPERTY TESTS)
    set_property(TEST ${_edge_all_tests} APPEND PROPERTY ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1")
endif()
if(ENABLE_TSAN)
    # Same default TSan policy for plain add_test() targets, including the
    # global ci/tsan.supp (SQLite + third-party open62541/Paho). The two named
    # fail-open Cyclone DDS exemptions must not receive a second, fail-closed
    # TSAN_OPTIONS entry.
    get_property(_edge_all_tests DIRECTORY PROPERTY TESTS)
    list(REMOVE_ITEM _edge_all_tests test_datahub_dds_mesh test_dds_qos_matrix)
    if(_edge_all_tests)
        set_property(TEST ${_edge_all_tests} APPEND PROPERTY ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
    endif()
endif()

# suites/core.cmake runs before suites/dcu.cmake defines test_dcu_mutex_marathon,
# so attach the SQLite pthreadMutexEnter TSan suppression after all suites load.
if(ENABLE_TSAN AND TARGET test_dcu_mutex_marathon)
    set_tests_properties(test_dcu_mutex_marathon PROPERTIES ENVIRONMENT
        "TSAN_OPTIONS=halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66:suppressions=${CMAKE_SOURCE_DIR}/ci/tsan.supp")
endif()
