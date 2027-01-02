add_executable(edgeos-launcher
    main.c
    config_load.c
    wire.c
    eapp_verify.c
    cgroup_delegate.c
    helper_client.c
    helper_request.c
    ../../infra/platform/src/edge_sd_notify.c
    ../../infra/storage/edge_infra_storage/edge_fs_sync.c)

# The tiny privileged helper owns every setuid/setgid/mount/chown/cgroup
# operation. It does not link JSON/Ed25519 parsing or the management socket.
add_executable(edgeos-launcher-helper
    helper_main.c
    helper_payload.c
    sandbox.c
    egress_broker.c
    helper_request.c
    cgroup_delegate.c
    ../../infra/platform/src/edge_launcher_spec.c
    ../../infra/platform/src/edge_sd_notify.c
    ../../infra/storage/edge_infra_storage/edge_fs_sync.c)

# Installed under /usr/libexec/edgeos, so the shared-library directory is
# ../../lib relative to $ORIGIN (not ../lib as for /usr/bin).
set_target_properties(edgeos-launcher edgeos-launcher-helper PROPERTIES
    INSTALL_RPATH "$ORIGIN/../../lib")

target_include_directories(edgeos-launcher PRIVATE
    ${CMAKE_SOURCE_DIR}/infra/platform/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/components/edge_app_host/include)
target_include_directories(edgeos-launcher-helper PRIVATE
    ${CMAKE_SOURCE_DIR}/infra/platform/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include
    ${CMAKE_SOURCE_DIR}/components/edge_app_host/include)

find_package(OpenSSL REQUIRED)
target_link_libraries(edgeos-launcher PRIVATE
    edge_foundation edge_linux_platform edge_common_interface cjson OpenSSL::Crypto)
target_link_libraries(edgeos-launcher-helper PRIVATE
    edge_common_interface OpenSSL::Crypto)

install(TARGETS edgeos-launcher edgeos-launcher-helper
        DESTINATION libexec/edgeos
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_EXECUTE)
