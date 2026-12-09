add_subdirectory(assembly)

# Weak launcher env-bypass gate: production returns false; unit tests link the
# strong override from tests/support. The explicit option exists only for
# unprivileged acceptance builds.
add_library(edge_launcher_env OBJECT launcher_bypass.c)
target_include_directories(edge_launcher_env PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(EDGEC_ALLOW_UNPRIVILEGED_TEST_BYPASS)
    target_compile_definitions(edge_launcher_env PRIVATE EDGEC_ALLOW_UNPRIVILEGED_TEST_BYPASS)
endif()
target_sources(edge_common_interface INTERFACE $<TARGET_OBJECTS:edge_launcher_env>)

# Composition-root-owned process state: definitions for the singletons that
# used to hide inside components/infra/foundation libraries.
add_library(edge_composition_state OBJECT process_state.c)
target_include_directories(edge_composition_state PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/foundation/include
    ${CMAKE_SOURCE_DIR}/components/edge_api/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/src/engines
    ${CMAKE_SOURCE_DIR}/components/edge_north/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/components/edge_session/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/infra/crypto/include
    ${CMAKE_SOURCE_DIR}/infra/platform/include
    ${CMAKE_SOURCE_DIR}/infra/drivers/io_drivers/include
    ${CMAKE_SOURCE_DIR}/infra/drivers/mqtt_transport/include
    ${CMAKE_SOURCE_DIR}/infra/uds_rpc/include
    ${CMAKE_SOURCE_DIR}/infra/storage/sqlite_adapters/include
    ${CMAKE_SOURCE_DIR}/infra/storage/edge_infra_storage/include
    ${CMAKE_SOURCE_DIR}/infra/edge_ports
    "${LOCAL_ROOT}/include"
    ${CMAKE_BINARY_DIR}
)
target_sources(edge_common_interface INTERFACE $<TARGET_OBJECTS:edge_composition_state>)
