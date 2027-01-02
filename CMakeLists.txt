cmake_minimum_required(VERSION 3.16)
project(EdgeC C)

# Distributable artifacts (Stage 0, ADR-0031): installed binaries must not
# carry build-machine paths. Install RPATH is $ORIGIN-relative and link-path
# directories are not appended; the build tree keeps its own RPATH so tests
# still run in place.
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib")
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)

# Single-product build: empty keeps the monorepo-wide target set. Valid values
# are exactly the products that declare products/<product>/product.yaml.
set(EDGEC_PRODUCT "" CACHE STRING "Build only one product (empty builds every product)")
file(GLOB _edgec_product_manifests RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/products"
     "${CMAKE_CURRENT_SOURCE_DIR}/products/*/product.yaml")
set(_edgec_products "")
foreach(_manifest IN LISTS _edgec_product_manifests)
    get_filename_component(_product "${_manifest}" DIRECTORY)
    list(APPEND _edgec_products "${_product}")
endforeach()
if(EDGEC_PRODUCT AND NOT EDGEC_PRODUCT IN_LIST _edgec_products)
    message(FATAL_ERROR "EDGEC_PRODUCT='${EDGEC_PRODUCT}' has no products/${EDGEC_PRODUCT}/product.yaml; valid values: ${_edgec_products}")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# [Build Optimization] Enable ccache if available
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    message(STATUS "[Build-Opt] Enabled ccache for compilation speedup")
endif()

# [Build Optimization] Option to bypass HMI web frontend builds
option(ENABLE_WEB_BUILD "Enable frontend Web UI compilation" ON)

# ==============================================================================
# 1. Environment & Path Configuration
# ==============================================================================
string(TOLOWER "${CMAKE_HOST_SYSTEM_NAME}" SYSTEM_NAME_LOWER)
set(LOCAL_ROOT "${CMAKE_SOURCE_DIR}/.local/${SYSTEM_NAME_LOWER}-${CMAKE_SYSTEM_PROCESSOR}")
list(APPEND CMAKE_PREFIX_PATH "${LOCAL_ROOT}")
list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")

# ==============================================================================
# 2. Find Dependencies
# ==============================================================================
find_package(libuv REQUIRED)
find_package(cJSON REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(zlog REQUIRED)
find_package(OpenSSL REQUIRED)
# Optional third-party stacks are found by the module/product that uses them
# (PahoMQTT/CURL/QuickJS in modules, iwasm in cmd/app-host). A product that does
# not link them must not require them at configure time.

# Python3 Interpreter detection (supports system python, venv, and virtual environments)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin/python3")
    set(Python3_EXECUTABLE "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin/python3")
elseif(EXISTS "/workspaces/edgeos/EdgeC/.venv/bin/python3")
    set(Python3_EXECUTABLE "/workspaces/edgeos/EdgeC/.venv/bin/python3")
endif()
find_package(Python3 COMPONENTS Interpreter REQUIRED)

# Declarative product closure: products/<p>/product.yaml is the single source
# of the module/adapter directories and feature flags for a single-product
# build. The generator validates the manifest schema and emits a CMake include.
if(EDGEC_PRODUCT)
    set(_edgec_product_cmake "${CMAKE_BINARY_DIR}/product_${EDGEC_PRODUCT}.cmake")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_product_cmake.py"
                --root "${CMAKE_CURRENT_SOURCE_DIR}"
                --product "${EDGEC_PRODUCT}"
                --output "${_edgec_product_cmake}"
        RESULT_VARIABLE _edgec_product_gen_res
        OUTPUT_VARIABLE _edgec_product_gen_out
        ERROR_VARIABLE _edgec_product_gen_err
    )
    if(NOT _edgec_product_gen_res EQUAL 0)
        message(FATAL_ERROR "[Product] product.yaml generation failed:\n${_edgec_product_gen_err}")
    endif()
    include("${_edgec_product_cmake}")
    message(STATUS "[Product] ${EDGEC_PRODUCT}: ${EDGEC_PRODUCT_MODULE_DIRS}")
endif()

# ==============================================================================
# 3. Kconfig Configuration System
# ==============================================================================
set(DOTCONFIG_FILE "${CMAKE_BINARY_DIR}/.config")
set(AUTOCONF_HEADER "${CMAKE_BINARY_DIR}/autoconf.h")

if(NOT CONF_FILE)
    if(EDGEC_PRODUCT STREQUAL "ftu" OR EDGEC_PRODUCT STREQUAL "dtu")
        set(CONF_FILE "${CMAKE_CURRENT_SOURCE_DIR}/targets/dist_terminal/prj.conf")
    elseif(EDGEC_PRODUCT)
        set(CONF_FILE "${CMAKE_CURRENT_SOURCE_DIR}/targets/${EDGEC_PRODUCT}/prj.conf")
    else()
        set(CONF_FILE "${CMAKE_CURRENT_SOURCE_DIR}/targets/iems/prj.conf")
    endif()
endif()

find_program(DEFCONFIG_BIN defconfig HINTS "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin")
find_program(GENCONFIG_BIN genconfig HINTS "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin")

# If defconfig is not found, check if kconfiglib can be imported or needs bootstrapping
if(NOT DEFCONFIG_BIN)
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -c "import kconfiglib"
        RESULT_VARIABLE kconfiglib_check
        OUTPUT_QUIET ERROR_QUIET
    )
    if(NOT kconfiglib_check EQUAL 0 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/setup_env.sh")
        message(STATUS "[Kconfig] Bootstrapping Python environment and dependencies...")
        execute_process(
            COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/setup_env.sh"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            RESULT_VARIABLE setup_res
        )
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin/python3")
            set(Python3_EXECUTABLE "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin/python3")
        endif()
        find_program(DEFCONFIG_BIN defconfig HINTS "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin")
        find_program(GENCONFIG_BIN genconfig HINTS "${CMAKE_CURRENT_SOURCE_DIR}/.venv/bin")
    endif()
endif()

if(DEFCONFIG_BIN)
    set(DEFCONFIG_CMD "${DEFCONFIG_BIN}")
else()
    set(DEFCONFIG_CMD "${Python3_EXECUTABLE}" -m defconfig)
endif()

if(GENCONFIG_BIN)
    set(GENCONFIG_CMD "${GENCONFIG_BIN}")
else()
    set(GENCONFIG_CMD "${Python3_EXECUTABLE}" -m genconfig)
endif()

execute_process(
    COMMAND ${CMAKE_COMMAND} -E env KCONFIG_CONFIG=${DOTCONFIG_FILE} srctree=${CMAKE_CURRENT_SOURCE_DIR}
            ${DEFCONFIG_CMD}
            --kconfig ${CMAKE_CURRENT_SOURCE_DIR}/Kconfig
            ${CONF_FILE}
    RESULT_VARIABLE kconfig_res
)

execute_process(
    COMMAND ${CMAKE_COMMAND} -E env KCONFIG_CONFIG=${DOTCONFIG_FILE} srctree=${CMAKE_CURRENT_SOURCE_DIR}
            ${GENCONFIG_CMD}
            --header-path ${AUTOCONF_HEADER}
            ${CMAKE_CURRENT_SOURCE_DIR}/Kconfig
    RESULT_VARIABLE genconfig_res
)

if(NOT EXISTS "${DOTCONFIG_FILE}" AND EXISTS "${CONF_FILE}")
    # Kconfig unavailable: merge committed default-y options first, then let
    # prj.conf override, so the fallback matches a real `defconfig` run.
    set(FALLBACK_CONFIG_CONTENT "")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/kconfig_defaults.conf")
        file(READ "${CMAKE_CURRENT_SOURCE_DIR}/scripts/kconfig_defaults.conf" KCONFIG_DEFAULTS_CONTENT)
        set(FALLBACK_CONFIG_CONTENT "${KCONFIG_DEFAULTS_CONTENT}\n")
    endif()
    file(READ "${CONF_FILE}" CONF_FILE_CONTENT)
    string(APPEND FALLBACK_CONFIG_CONTENT "${CONF_FILE_CONTENT}")
    file(WRITE "${DOTCONFIG_FILE}" "${FALLBACK_CONFIG_CONTENT}")
endif()

if(NOT EXISTS "${AUTOCONF_HEADER}")
    message(WARNING "[Kconfig] ${AUTOCONF_HEADER} was not generated; creating fallback header from config")
    set(AUTOCONF_CONTENT "/* Auto-generated fallback autoconf.h */\n#ifndef AUTOCONF_H\n#define AUTOCONF_H\n")
    if(EXISTS "${DOTCONFIG_FILE}")
        file(STRINGS "${DOTCONFIG_FILE}" CFG_LINES)
        foreach(line ${CFG_LINES})
            if(line MATCHES "^CONFIG_([^=]+)=(.*)$")
                set(C_KEY "CONFIG_${CMAKE_MATCH_1}")
                set(C_VAL ${CMAKE_MATCH_2})
                if(C_VAL STREQUAL "y")
                    string(APPEND AUTOCONF_CONTENT "#define ${C_KEY} 1\n")
                elseif(NOT C_VAL STREQUAL "n")
                    string(APPEND AUTOCONF_CONTENT "#define ${C_KEY} ${C_VAL}\n")
                endif()
            endif()
        endforeach()
    endif()
    string(APPEND AUTOCONF_CONTENT "#ifndef CONFIG_EDGEC_TIER\n#define CONFIG_EDGEC_TIER \"BASIC\"\n#endif\n")
    string(APPEND AUTOCONF_CONTENT "#endif /* AUTOCONF_H */\n")
    file(WRITE "${AUTOCONF_HEADER}" "${AUTOCONF_CONTENT}")
endif()

# Parse .config for CMake usage
if(EXISTS "${DOTCONFIG_FILE}")
    file(STRINGS "${DOTCONFIG_FILE}" CONFIG_LINES)
    foreach(line ${CONFIG_LINES})
        if(line MATCHES "^CONFIG_([^=]+)=(.*)$")
            set(CONF_KEY "CONFIG_${CMAKE_MATCH_1}")
            set(CONF_VAL ${CMAKE_MATCH_2})
            if(CONF_VAL STREQUAL "y")
                set(${CONF_KEY} ON)
                add_definitions(-D${CONF_KEY})
            elseif(CONF_VAL STREQUAL "n")
                set(${CONF_KEY} OFF)
            else()
                set(${CONF_KEY} ${CONF_VAL})
                add_definitions(-D${CONF_KEY}=${CONF_VAL})
            endif()
        elseif(line MATCHES "^# CONFIG_([^ ]+) is not set")
            set(CONF_KEY "CONFIG_${CMAKE_MATCH_1}")
            set(${CONF_KEY} OFF)
        endif()
    endforeach()
else()
    message(WARNING "[Kconfig] ${DOTCONFIG_FILE} was not generated; skipping config parsing")
endif()

set(HAVE_DDS_HEADERS OFF)
if(EXISTS "${LOCAL_ROOT}/include/ddsc/dds.h" OR EXISTS "${LOCAL_ROOT}/include/dds/dds.h" OR EXISTS "${CMAKE_SOURCE_DIR}/third-party/cyclonedds/include/dds/dds.h")
    set(HAVE_DDS_HEADERS ON)
else()
    set(CONFIG_EDGE_INFRA_DDS OFF)
    remove_definitions(-DCONFIG_EDGE_INFRA_DDS)
    add_compile_definitions(CONFIG_EDGE_INFRA_DDS=0)
endif()

# ==============================================================================
# 4. Common Build Options (Interface Target)
# ==============================================================================
add_library(edge_common_interface INTERFACE)
target_include_directories(edge_common_interface INTERFACE
    "${CMAKE_SOURCE_DIR}/sdk/c/include"
    "${CMAKE_SOURCE_DIR}/foundation/include"
    "${CMAKE_BINARY_DIR}"
    SYSTEM "${LOCAL_ROOT}/include"
)
target_compile_definitions(edge_common_interface INTERFACE _DEFAULT_SOURCE)
option(COVERAGE "Enable code coverage reporting" OFF)
option(ENABLE_COVERAGE "Enable code coverage reporting" OFF)

target_compile_options(edge_common_interface INTERFACE -Wall -Wextra -Wformat=2 -Wconversion
    # 函数指针类型不匹配是**静默 UB**：多传的参数被忽略、少传的读到垃圾。
    # IEC104 的 req_prepare 就因此少两个形参而没被发现（写请求一直在发读帧）。
    -Werror=incompatible-pointer-types
    # 低成本高信号的 C 约束：K&R 声明、重复分支/条件、跨初始化 goto、
    # 变量遮蔽、VLA、指针算术与未定义宏。
    -Wstrict-prototypes -Wold-style-definition
    -Wduplicated-cond -Wduplicated-branches -Wlogical-op
    -Wjump-misses-init -Wshadow -Wvla -Wpointer-arith -Wundef
    -Wmissing-prototypes
    # 隐式函数声明在 C17 只是 warning；增量构建/未重编的测试会漏网（D1-21
    # 合并树 clean build 才抓到）。按错误处理，与构建方式无关。
    -Werror=implicit-function-declaration -Werror=implicit-int)
if(COVERAGE OR ENABLE_COVERAGE)
    target_compile_options(edge_common_interface INTERFACE --coverage)
    target_link_options(edge_common_interface INTERFACE --coverage)
endif()

option(ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
option(EDGEC_ALLOW_UNPRIVILEGED_TEST_BYPASS
       "Let an unprivileged acceptance build honor the launcher env bypass" OFF)

if(ENABLE_ASAN)
    target_compile_options(edge_common_interface INTERFACE -fsanitize=address -fno-omit-frame-pointer)
    target_link_options(edge_common_interface INTERFACE -fsanitize=address)
endif()

if(ENABLE_TSAN)
    target_compile_options(edge_common_interface INTERFACE -fsanitize=thread -fno-omit-frame-pointer)
    target_link_options(edge_common_interface INTERFACE -fsanitize=thread)
endif()

if(ENABLE_UBSAN)
    target_compile_options(edge_common_interface INTERFACE -fsanitize=undefined -fno-omit-frame-pointer -fsanitize=float-divide-by-zero -fsanitize=bounds-strict)
    target_link_options(edge_common_interface INTERFACE -fsanitize=undefined)
endif()

# W1-04 release hardening: PIE, stack canary, fortify source, Full RELRO, NX stack.
# RelWithDebInfo is a production build too; Debug keeps sanitizers usable.
target_compile_options(edge_common_interface INTERFACE
    $<$<CONFIG:Release,RelWithDebInfo>:-fstack-protector-strong>
    $<$<CONFIG:Release,RelWithDebInfo>:-D_FORTIFY_SOURCE=2>
    $<$<CONFIG:Release,RelWithDebInfo>:-fPIE>)
target_link_options(edge_common_interface INTERFACE
    $<$<CONFIG:Release,RelWithDebInfo>:-pie>
    $<$<CONFIG:Release,RelWithDebInfo>:-Wl,-z,relro,-z,now>
    $<$<CONFIG:Release,RelWithDebInfo>:-Wl,-z,noexecstack>)

# Dead-code elimination for production configs: per-function/data sections
# plus --gc-sections so product binaries do not carry unreferenced code or
# data pulled in from static archives (iems exceeded its shrink-only waiver
# ceiling by 4 KiB in the coverage build; function sections reclaimed well
# over 100 KiB without cutting any feature). Stage 2 tail: data sections
# added on top (iems Release stripped 5,212 -> ~5,010 KiB together with the
# same flags on the vendored open62541 objects, which do not link this
# interface; see third-party/CMakeLists.txt). Debug keeps whole-object
# linking for sanitizers.
target_compile_options(edge_common_interface INTERFACE
    $<$<CONFIG:Release,RelWithDebInfo>:-ffunction-sections>
    $<$<CONFIG:Release,RelWithDebInfo>:-fdata-sections>)
# Stage 5 (iems waiver debt, shrink-only): production configs compile -Os
# instead of the default Release -O3. Measured on iems x86_64 Release
# stripped: 4,848 -> 4,368 KiB (-480 KiB) with no feature cut and no new
# warnings; the same flag on the vendored open62541 objects (which do not
# link this interface) is in third-party/CMakeLists.txt. This is the -Os
# decision the waiver reason anticipated; Debug is unchanged. Appended
# after the config flags, so -Os wins over -O3 for interface consumers.
target_compile_options(edge_common_interface INTERFACE
    $<$<CONFIG:Release,RelWithDebInfo>:-Os>)
target_link_options(edge_common_interface INTERFACE
    $<$<CONFIG:Release,RelWithDebInfo>:-Wl,--gc-sections>)
# Stage 7 (iems waiver debt, shrink-only): production C code carries no
# unwind tables. The tree is C-only (no exceptions), and first-party code
# uses neither pthread_cancel nor backtrace(), so .eh_frame/.eh_frame_hdr
# (~470 KiB of the iems binary, ~212 KiB of it first-party + open62541)
# is dead weight in production. Measured on iems x86_64 Release stripped
# together with the same flags on the non-interface libraries below and
# on the vendored open62541 objects: 4,368 -> 4,048 KiB, under the
# 4,096 KiB budget, no feature cut, no new warnings. Sanitizer builds
# keep unwind tables for usable stack traces; Debug is unchanged.
if(NOT ENABLE_ASAN AND NOT ENABLE_TSAN AND NOT ENABLE_UBSAN)
    target_compile_options(edge_common_interface INTERFACE
        $<$<CONFIG:Release,RelWithDebInfo>:-fno-asynchronous-unwind-tables>
        $<$<CONFIG:Release,RelWithDebInfo>:-fno-unwind-tables>)
endif()

# Stage 8 (iems waiver debt, shrink-only): measured, portable
# size reductions for production configs. Sanitizer builds keep the
# Stage 7 behavior (unwind tables, no LTO) for usable diagnostics.
# 1) LTO/IPO on first-party targets (open62541 stays non-LTO, see
#    third-party/CMakeLists.txt): iems x86_64 coverage caliber
#    4,749 -> 4,692 KiB stripped locally (gcc 13, all targets build).
#    Default OFF (opt-in -DEDGEC_LTO=ON): with LTO on by default the
#    CI ci:full non-sanitizer jobs (ubuntu-22.04 gcc 11 + ccache +
#    Ninja, full target set) failed Configure & Build while the
#    sanitizer jobs and the WebUI Release product build passed;
#    flipping only this default back off turned release/arm64/
#    trimmed green again (PR #671 bisect). Root-cause target not yet
#    isolated; do not re-enable by default until it is. LTO exposed
#    one dead NULL check on a fixed array (stream_engine.c), removed
#    in the same change; no new warnings otherwise.
# 2) Discard .eh_frame/.eh_frame_hdr arriving via prebuilt .local
#    archives (sqlite3/curl/paho/quickjs/libuv/cjson), which cannot
#    be recompiled with the Stage 7 flags: -225 KiB coverage caliber
#    (cmake/discard-eh-frame.ld). Linker support is probed; linkers
#    without supplementary-script /DISCARD/ skip it.
# 3) RELR packed relative relocations (-z pack-relative-relocs):
#    .rela.dyn is ~407 KiB in the coverage caliber and RELR measured
#    -401 KiB, but DT_RELR needs glibc >= 2.36 at load time (the CI
#    ubuntu-22.04 / glibc 2.35 runner cannot execute such a binary),
#    so it is enabled only when the target sysroot glibc is >= 2.36
#    and the linker accepts it. On older-glibc targets the binary is
#    unchanged; the waiver ceiling therefore tracks the CI caliber
#    without RELR. ICF (--icf=safe) was measured at -3 KiB and needs
#    lld, which CI does not install: not adopted.
option(EDGEC_LTO "Enable LTO/IPO for production configs" OFF)
if(NOT ENABLE_ASAN AND NOT ENABLE_TSAN AND NOT ENABLE_UBSAN)
    if(EDGEC_LTO)
        include(CheckIPOSupported)
        check_ipo_supported(RESULT _edgec_ipo_ok OUTPUT _edgec_ipo_msg)
        if(_edgec_ipo_ok)
            set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
            set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON)
        else()
            message(STATUS "LTO/IPO not supported, skipping: ${_edgec_ipo_msg}")
        endif()
    endif()
    include(CheckCSourceCompiles)
    set(_edgec_saved_required_link_options "${CMAKE_REQUIRED_LINK_OPTIONS}")
    set(CMAKE_REQUIRED_LINK_OPTIONS
        "-Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/cmake/discard-eh-frame.ld")
    check_c_source_compiles("int main(void) { return 0; }"
        EDGEC_LINKER_DISCARD_EH_FRAME)
    set(CMAKE_REQUIRED_LINK_OPTIONS "-Wl,-z,pack-relative-relocs")
    check_c_source_compiles("
        #include <features.h>
        #if !defined(__GLIBC__) || (__GLIBC__ < 2) || \
            (__GLIBC__ == 2 && __GLIBC_MINOR__ < 36)
        #error DT_RELR needs glibc >= 2.36
        #endif
        int main(void) { return 0; }"
        EDGEC_LINKER_RELR_GLIBC236)
    set(CMAKE_REQUIRED_LINK_OPTIONS "${_edgec_saved_required_link_options}")
    unset(_edgec_saved_required_link_options)
    if(EDGEC_LINKER_DISCARD_EH_FRAME)
        target_link_options(edge_common_interface INTERFACE
            "$<$<CONFIG:Release,RelWithDebInfo>:-Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/cmake/discard-eh-frame.ld>")
    endif()
    if(EDGEC_LINKER_RELR_GLIBC236)
        target_link_options(edge_common_interface INTERFACE
            $<$<CONFIG:Release,RelWithDebInfo>:-Wl,-z,pack-relative-relocs>)
    endif()
endif()


# ==============================================================================
# 5. Modular Packages
# ==============================================================================
add_subdirectory(third-party)
add_subdirectory(foundation)

# Pure domain contexts: no framework, database, zlog or infra dependencies.
if(EDGEC_PRODUCT)
    foreach(_domain IN LISTS EDGEC_PRODUCT_DOMAINS)
        add_subdirectory(domain/${_domain})
    endforeach()
else()
    add_subdirectory(domain/common)
    add_subdirectory(domain/dcu_grid)
    add_subdirectory(domain/iems_ess)
    add_subdirectory(domain/app_governance)
    add_subdirectory(domain/dist_terminal)
endif()

# True per-product closure: a single-product build adds only the directories
# declared by products/<p>/product.yaml (generated above). The all-product
# build keeps the monorepo-wide target set.
if(EDGEC_PRODUCT)
    set(_edgec_modules ${EDGEC_PRODUCT_MODULE_DIRS})
else()
    set(_edgec_modules
        components/dlt698_codec
        components/dlms_cosem_codec
        components/modbus_codec
        components/can_j1939_codec
        components/bacnet_codec
        components/edge_core
        components/edge_runtime
        infra/crypto
        infra/core
        components/data_plane/stream_ring
        infra/drivers/io_drivers
        infra/platform
        components/edge_session
        components/edge_io
        components/edge_api
        infra/uds_rpc
        components/edge_north
        infra/drivers/mqtt_transport
        components/edge_mgmt
        components/edge_app_host
        components/edge_mcp
        components/data_plane/point_store
        infra/datahub_bridges
        infra/edge_ports
        infra/storage/sqlite_adapters
        targets/common
        infra/mcp_industry
        components/acq
        components/event
        components/time
        components/control
        components/calibration
        components/paramset
        components/wal_ring_store
        components/ota_state_machine
        components/data_plane/script_eapp_host
        infra/rt_coprocessor
        infra/iec104_transport
    )
endif()
# The unified FTU/DTU closure is self-contained; the shared assembly package
# carries DCU/IEMS composition roots and their module include graph.
if(NOT (DEFINED EDGEC_PRODUCT AND (EDGEC_PRODUCT STREQUAL "ftu" OR EDGEC_PRODUCT STREQUAL "dtu")))
    if(NOT "targets/common" IN_LIST _edgec_modules)
        add_subdirectory(targets/common)
    endif()
endif()
foreach(_module IN LISTS _edgec_modules)
    add_subdirectory(${_module})
endforeach()

# ==============================================================================
# 6. Applications & Tests
# ==============================================================================
include(WebBuild)
include(EdgeInstall)

if(EDGEC_PRODUCT)
    # Single-product mode: only the selected product, its required helpers and
    # its own/module tests. tests/CMakeLists.txt selects the matching suite.
    message(STATUS "[Build] Single-product mode: ${EDGEC_PRODUCT} (CONF_FILE=${CONF_FILE})")
    if(EDGEC_PRODUCT STREQUAL "ftu" OR EDGEC_PRODUCT STREQUAL "dtu")
        add_subdirectory(targets/dist_terminal)
    else()
        add_subdirectory(targets/${EDGEC_PRODUCT})
    endif()
    if(EDGEC_PRODUCT STREQUAL "iems" OR EDGEC_PRODUCT STREQUAL "edge-gateway")
        add_subdirectory(targets/edgeos-launcher)
        add_subdirectory(targets/app-host)
    endif()
    enable_testing()
    find_package(cmocka REQUIRED)
    add_subdirectory(tests)
else()
    add_subdirectory(targets/iems)
    add_subdirectory(targets/dcu)
    add_subdirectory(targets/dist_terminal)
    add_subdirectory(targets/edge-gateway)
    add_subdirectory(targets/edgeos-launcher)
    add_subdirectory(targets/app-host)
    enable_testing()
    # cmocka is linked only by tests/ (tests/CMakeLists.txt); keep it out of the
    # top-level dependency list so -DEDGEC_PRODUCT=<p> does not require the test
    # framework, while the default all-product build still does.
    find_package(cmocka REQUIRED)
    add_subdirectory(tests)
    add_subdirectory(fuzz)
    add_subdirectory(examples/custom_driver)
    add_subdirectory(examples/custom_algo)
    add_subdirectory(examples/extension_apps/taiqu-algo)
    add_subdirectory(tools/edgeos-pack)
    add_subdirectory(tools/appctl)
    add_subdirectory(tools/edgeos-backup)
endif()

# Stage 7 (iems waiver debt, shrink-only): first-party libraries that do
# not link edge_common_interface (foundation/domain purity, plus a few
# component/target libraries) missed the production size flags above and
# compiled -O3 whole-object with unwind tables. Apply the same
# production-only set directly; together with the interface and
# open62541 flags this is the measured 4,368 -> 4,048 KiB iems delta.
# if(TARGET) keeps single-product builds (subset of directories) working.
foreach(_edgec_size_lib
        edge_foundation edge_log edge_math edge_netbuf edge_crypto edge_codec
        edge_dlt698_codec edge_dlms_cosem_codec edge_modbus_codec
        edge_can_j1939_codec edge_bacnet_codec
        edge_domain_common edge_domain_dcu_grid edge_domain_iems_ess
        edge_domain_app_governance edge_domain_dist_terminal
        edge_mcp edge_mcp_industry edge_runtime edge_session
        edge_opcua_history_sqlite edge_launcher_env edge_iec104_transport
        iems_vendor iems_points dcu_app_lib)
    if(TARGET ${_edgec_size_lib})
        target_compile_options(${_edgec_size_lib} PRIVATE
            $<$<CONFIG:Release,RelWithDebInfo>:-Os>
            $<$<CONFIG:Release,RelWithDebInfo>:-ffunction-sections>
            $<$<CONFIG:Release,RelWithDebInfo>:-fdata-sections>)
        if(NOT ENABLE_ASAN AND NOT ENABLE_TSAN AND NOT ENABLE_UBSAN)
            target_compile_options(${_edgec_size_lib} PRIVATE
                $<$<CONFIG:Release,RelWithDebInfo>:-fno-asynchronous-unwind-tables>
                $<$<CONFIG:Release,RelWithDebInfo>:-fno-unwind-tables>)
        endif()
    endif()
endforeach()
unset(_edgec_size_lib)

# ==============================================================================
# 7. CPack Packaging Configuration
# ==============================================================================
set(CPACK_PACKAGE_NAME "EdgeOS")
set(CPACK_PACKAGE_VENDOR "EdgeOS Team")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "EdgeOS Industrial Edge Computing Platform")
# Version is injected from the git tag (vX.Y.Z); -DEDGEC_VERSION overrides.
# Without a tag the package is an explicit 0.0.0 dev build, never a fake
# release version. Release CI derives the same version from the tag ref.
set(EDGEC_VERSION "" CACHE STRING "Package version override (default: git describe)")
if(NOT EDGEC_VERSION)
    find_package(Git QUIET)
    if(GIT_FOUND)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" describe --tags --match "v[0-9]*" --abbrev=0
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            OUTPUT_VARIABLE _edgec_git_tag
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        string(REGEX REPLACE "^v" "" EDGEC_VERSION "${_edgec_git_tag}")
    endif()
endif()
if(NOT EDGEC_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    set(EDGEC_VERSION "0.0.0")
    message(STATUS "[Package] No vX.Y.Z git tag found; packaging as 0.0.0 dev build")
endif()
# Split X.Y.Z with regex, not list(GET): the architecture-graph guard treats
# cmake list subcommands as unregistered parse gaps in this file.
string(REGEX REPLACE "^([0-9]+)\\..*" "\\1" CPACK_PACKAGE_VERSION_MAJOR "${EDGEC_VERSION}")
string(REGEX REPLACE "^[0-9]+\\.([0-9]+)\\..*" "\\1" CPACK_PACKAGE_VERSION_MINOR "${EDGEC_VERSION}")
string(REGEX REPLACE "^[0-9]+\\.[0-9]+\\.([0-9]+)$" "\\1" CPACK_PACKAGE_VERSION_PATCH "${EDGEC_VERSION}")
set(CPACK_PACKAGE_VERSION "${EDGEC_VERSION}")
# Packaged binaries are stripped; the build tree keeps symbols for debugging.
set(CPACK_STRIP_FILES TRUE)
# Architecture-specific names keep x86_64 and arm64 artifacts from colliding.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(EDGEC_PACKAGE_ARCH "aarch64")
    set(EDGEC_DEBIAN_ARCH "arm64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(EDGEC_PACKAGE_ARCH "x86_64")
    set(EDGEC_DEBIAN_ARCH "amd64")
else()
    message(FATAL_ERROR "Unsupported package architecture: ${CMAKE_SYSTEM_PROCESSOR}")
endif()
set(CPACK_GENERATOR "TGZ;DEB")
set(CPACK_PACKAGE_FILE_NAME
    "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-Linux-${EDGEC_PACKAGE_ARCH}")
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "${EDGEC_DEBIAN_ARCH}")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "EdgeOS Architect <dev@edgeos.io>")
set(CPACK_DEBIAN_PACKAGE_SECTION "devel")
# System packages: FW100-4 packaging contract (deploy layout under /usr,
# configuration under /etc). Private .local libraries are bundled into
# /usr/lib by cmake/EdgePackaging.cmake, so Depends only names system libs.
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libc6, libssl3")
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    "${CMAKE_SOURCE_DIR}/packaging/debian/conffiles;${CMAKE_SOURCE_DIR}/packaging/debian/postinst;${CMAKE_SOURCE_DIR}/packaging/debian/postrm")
include(EdgePackaging)
include(CPack)
