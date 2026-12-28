# ==============================================================================
# EdgeOS Infrastructure & Driver Subsystem (edge_infra)
# ==============================================================================

set(INFRA_SOURCES
    src/edge_infra_base.c
    src/edge_anti_corruption.c
    ../storage/edge_infra_storage/timeseries_compressor.c
    ../storage/edge_infra_storage/point_store_persist.c
    ../storage/edge_infra_storage/edge_fs_sync.c
    ../dds_shm/bus_dds/dds_topology_monitor.c
    src/edge_bus_resilience.c
    src/edge_loop_drain.c
)

set(INFRA_PUBLIC_LIBS edge_common_interface edge_core)
set(INFRA_PRIVATE_LIBS libuv::uv_a zlog::zlog)

# Storage: SQLite Service & Driver (Kconfig: CONFIG_EDGE_INFRA_SQLITE)
if(CONFIG_EDGE_INFRA_SQLITE)
    list(APPEND INFRA_SOURCES
        ../storage/edge_infra_storage/sqlite_service.c
        ../storage/edge_infra_storage/sqlite_service_maint.c
        ../storage/edge_infra_storage/sqlite_storage_driver.c
        ../storage/edge_infra_storage/telemetry_chunks.c
        src/edge_time_trust.c
    )
    list(APPEND INFRA_PRIVATE_LIBS SQLite::SQLite3)
endif()

# Distributed Bus: CycloneDDS Backend (Kconfig: CONFIG_EDGE_INFRA_DDS)
# EDGE_HAVE_DDS_BACKEND is generated here, next to the source it describes, and is the
# only switch the C side checks. Kconfig-derived macros (CONFIG_*, autoconf.h) can
# disagree with what CMake actually compiled, and that disagreement is exactly what
# broke the trimmed link (#416).
if(CONFIG_EDGE_INFRA_DDS AND HAVE_DDS_HEADERS)
    list(APPEND INFRA_SOURCES
        ../dds_shm/bus_dds/datahub_dds.c
    )
    list(APPEND INFRA_PUBLIC_LIBS cyclonedds)
    set(EDGE_HAVE_DDS_BACKEND ON)
endif()


# ==============================================================================
# IDL Code Generation & Header Preparation
# ==============================================================================
set(IDL_GEN_DIR "${CMAKE_BINARY_DIR}/idl_generated")
file(MAKE_DIRECTORY "${IDL_GEN_DIR}")

find_program(IDLC_BIN idlc HINTS "${LOCAL_ROOT}/bin")
if(IDLC_BIN AND EXISTS "${CMAKE_SOURCE_DIR}/contracts/idl/dlt698_objects.idl")
    execute_process(
        COMMAND "${IDLC_BIN}" -o "${IDL_GEN_DIR}" "${CMAKE_SOURCE_DIR}/contracts/idl/dlt698_objects.idl"
        OUTPUT_QUIET ERROR_QUIET
        RESULT_VARIABLE idlc_res
    )
endif()

if(NOT EXISTS "${IDL_GEN_DIR}/dlt698_objects.h" AND EXISTS "${CMAKE_SOURCE_DIR}/contracts/idl/generated/dlt698_objects.h")
    file(COPY "${CMAKE_SOURCE_DIR}/contracts/idl/generated/dlt698_objects.h" DESTINATION "${IDL_GEN_DIR}")
    file(COPY "${CMAKE_SOURCE_DIR}/contracts/idl/generated/dlt698_objects.c" DESTINATION "${IDL_GEN_DIR}")
endif()

add_library(edge_infra STATIC
    ${INFRA_SOURCES}
)

# Authoritative backend availability. PUBLIC so every consumer (edge_bootstrap, the
# products, the stub definitions in edge_infra_base.c) sees the same answer as the
# source list above.
if(EDGE_HAVE_DDS_BACKEND)
    target_compile_definitions(edge_infra PUBLIC EDGE_HAVE_DDS_BACKEND=1)
endif()

target_include_directories(edge_infra PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../storage/edge_infra_storage/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../dds_shm/bus_dds/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/point_store/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${IDL_GEN_DIR}
    ${CMAKE_SOURCE_DIR}/contracts/idl/generated
)

target_link_libraries(edge_infra PUBLIC ${INFRA_PUBLIC_LIBS})
target_link_libraries(edge_infra PRIVATE ${INFRA_PRIVATE_LIBS} edge_point_store)
