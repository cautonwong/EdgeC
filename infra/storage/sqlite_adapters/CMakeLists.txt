add_library(edge_sqlite_adapters STATIC
    src/app_repo_sqlite.c
    src/app_points_sqlite.c
    src/app_point_history_sqlite.c
    src/app_stream_sqlite.c
    src/app_settings_sqlite.c
    src/edge_authz_sqlite.c
    src/stream_sqlite_adapter.c
    src/snf_sqlite_adapter.c
    src/edge_params_sqlite_adapter.c
    src/edge_secret_sqlite.c
    src/edge_app_task_sqlite.c
    src/edge_registry_snapshot.c
    src/edge_backup.c
    src/edge_tar.c
    src/edge_digest.c
    src/edge_app_export.c
    src/history_bundle.c
    src/alarm_history_sqlite.c
    src/alarm_history_migration.c
    src/snapshot_csv_adapter.c
    src/snapshot_csv_maintenance.c
    src/app_grant_cache_sqlite.c
    src/app_quota_sqlite.c
    src/app_tx_sqlite.c
)
find_package(OpenSSL REQUIRED)

target_include_directories(edge_sqlite_adapters PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/components/data_plane/stream_ring/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/components/edge_north/include
    ${CMAKE_SOURCE_DIR}/domain/app_governance/include
    ${CMAKE_SOURCE_DIR}/foundation/include
)

if(CONFIG_EDGEC_PERSISTENCE)
    target_sources(edge_sqlite_adapters PRIVATE src/persistence_mgr.c)
endif()

target_link_libraries(edge_sqlite_adapters PUBLIC
    edge_core
    edge_infra
    edge_stream
    edge_mgmt
    edge_north
    edge_log
    edge_common_interface
    edge_domain_app_governance
)
target_link_libraries(edge_sqlite_adapters PRIVATE SQLite::SQLite3 cjson OpenSSL::Crypto pthread)

# open62541 history backend for the OPC UA server engine. Kept as its own
# archive so products that link edge_sqlite_adapters do not also pull open62541.
add_library(edge_opcua_history_sqlite STATIC src/opcua_history_sqlite.c)
target_include_directories(edge_opcua_history_sqlite PUBLIC include)
target_link_libraries(edge_opcua_history_sqlite PUBLIC SQLite::SQLite3 PRIVATE open62541::open62541)
