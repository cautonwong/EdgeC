# third-party/CMakeLists.txt
cmake_minimum_required(VERSION 3.16)

set(LOCAL_CYCLONE_LIB "${LOCAL_ROOT}/lib/libddsc.so")
set(LOCAL_CYCLONE_INC "${LOCAL_ROOT}/include")

if(EXISTS "${LOCAL_CYCLONE_LIB}")
    add_library(cyclonedds UNKNOWN IMPORTED GLOBAL)
    set_target_properties(cyclonedds PROPERTIES
        IMPORTED_LOCATION "${LOCAL_CYCLONE_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${LOCAL_CYCLONE_INC}"
    )
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cyclonedds/src/cyclonedds.c")
    add_library(cyclonedds STATIC
        cyclonedds/src/cyclonedds.c
    )
    target_include_directories(cyclonedds PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/cyclonedds/include
        ${CMAKE_CURRENT_SOURCE_DIR}/cyclonedds/src/core/ddsc/include
        ${CMAKE_CURRENT_SOURCE_DIR}/cyclonedds/src/ddsrt/include
    )
    set_target_properties(cyclonedds PROPERTIES
        C_STANDARD 99
        C_STANDARD_REQUIRED ON
    )
else()
    add_library(cyclonedds INTERFACE)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cyclonedds/include")
        target_include_directories(cyclonedds INTERFACE
            ${CMAKE_CURRENT_SOURCE_DIR}/cyclonedds/include
        )
    endif()
endif()

if(NOT TARGET ddsc)
    add_library(ddsc ALIAS cyclonedds)
endif()

set(_edgec_c_flags_saved "${CMAKE_C_FLAGS}")
set(UA_ENABLE_AMALGAMATION OFF CACHE BOOL "" FORCE)
# G3: historical access + encrypted endpoints use the plugins vendored in
# third-party/open62541 (memory history backend, OpenSSL policies). Encryption
# stays available only when OpenSSL was found; the top-level project requires
# it, but a standalone third-party build must not.
option(EDGEC_OPCUA_HISTORIZING "Enable open62541 historical access" ON)
find_package(OpenSSL QUIET)
if(OPENSSL_FOUND)
    set(_edgec_opcua_encryption OPENSSL)
else()
    set(_edgec_opcua_encryption OFF)
endif()
set(EDGEC_OPCUA_ENCRYPTION "${_edgec_opcua_encryption}" CACHE STRING
    "open62541 encryption backend (OFF or OPENSSL)")
set_property(CACHE EDGEC_OPCUA_ENCRYPTION PROPERTY STRINGS OFF OPENSSL)
set(UA_ENABLE_HISTORIZING ${EDGEC_OPCUA_HISTORIZING} CACHE BOOL "" FORCE)
set(UA_ENABLE_PUBSUB OFF CACHE BOOL "" FORCE)
set(UA_ENABLE_ENCRYPTION "${EDGEC_OPCUA_ENCRYPTION}" CACHE STRING "" FORCE)
set(UA_NAMESPACE_ZERO REDUCED CACHE STRING "" FORCE)
set(UA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(UA_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(UA_BUILD_UNIT_TESTS OFF CACHE BOOL "" FORCE)
# tests/ and examples/ are not vendored. Force the remaining upstream options
# that reference them (fuzzing uses tests/fuzz, interop uses tests/interop) so a
# stale cache or caller cannot re-enable a path that no longer exists.
set(UA_BUILD_FUZZING OFF CACHE BOOL "" FORCE)
set(UA_BUILD_FUZZING_CORPUS OFF CACHE BOOL "" FORCE)
set(UA_BUILD_OSS_FUZZ OFF CACHE BOOL "" FORCE)
set(UA_BUILD_INTEROP_TESTS OFF CACHE BOOL "" FORCE)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
add_subdirectory(open62541)
# Stage 8: keep open62541 out of LTO even though the top level enables
# config-specific IPO (CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE),
# which would otherwise override the directory OFF above. The measured
# iems LTO delta is first-party only; LTO over the generated
# namespace-zero TU is unmeasured build-time/memory risk in CI.
set_target_properties(open62541-object open62541-plugins PROPERTIES
    INTERPROCEDURAL_OPTIMIZATION OFF
    INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF
    INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO OFF)
set(CMAKE_C_FLAGS "${_edgec_c_flags_saved}" CACHE STRING "" FORCE)
target_compile_options(open62541-object PRIVATE -fno-strict-aliasing)
target_compile_options(open62541-plugins PRIVATE -fno-strict-aliasing)
# Stage 2 tail (iems waiver debt): open62541 is the largest single archive in
# the iems binary (~1,508 KiB of ~5,212 KiB stripped) and does not link
# edge_common_interface, so it missed the per-function/data sections that
# let the product link's --gc-sections drop unreferenced OPC UA code/data.
# Same production-only flags as the top-level interface; no feature change.
target_compile_options(open62541-object PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo>:-ffunction-sections>
    $<$<CONFIG:Release,RelWithDebInfo>:-fdata-sections>)
target_compile_options(open62541-plugins PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo>:-ffunction-sections>
    $<$<CONFIG:Release,RelWithDebInfo>:-fdata-sections>)
# Stage 5 (iems waiver debt): same production -Os as edge_common_interface
# (see top-level CMakeLists.txt for the measured iems delta).
target_compile_options(open62541-object PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo>:-Os>)
target_compile_options(open62541-plugins PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo>:-Os>)
# Stage 7 (iems waiver debt): same production no-unwind-tables as
# edge_common_interface; open62541 is C and throws nothing across the
# product boundary. Sanitizer builds keep unwind tables.
if(NOT ENABLE_ASAN AND NOT ENABLE_TSAN AND NOT ENABLE_UBSAN)
    target_compile_options(open62541-object PRIVATE
        $<$<CONFIG:Release,RelWithDebInfo>:-fno-asynchronous-unwind-tables>
        $<$<CONFIG:Release,RelWithDebInfo>:-fno-unwind-tables>)
    target_compile_options(open62541-plugins PRIVATE
        $<$<CONFIG:Release,RelWithDebInfo>:-fno-asynchronous-unwind-tables>
        $<$<CONFIG:Release,RelWithDebInfo>:-fno-unwind-tables>)
endif()
