add_executable(edgeos-launcher
    main.c
    config_load.c
    sandbox.c
    egress_broker.c
    wire.c
    eapp_verify.c
    ../../infra/platform/src/edge_sd_notify.c
    ../../infra/storage/edge_infra_storage/edge_fs_sync.c)

# Installed under /usr/libexec/edgeos, so the shared-library directory is
# ../../lib relative to $ORIGIN (not ../lib as for /usr/bin).
set_target_properties(edgeos-launcher PROPERTIES
    INSTALL_RPATH "$ORIGIN/../../lib")

target_include_directories(edgeos-launcher PRIVATE
    ${CMAKE_SOURCE_DIR}/infra/platform/include
    ${CMAKE_SOURCE_DIR}/components/edge_mgmt/include)

find_package(OpenSSL REQUIRED)
target_link_libraries(edgeos-launcher PRIVATE
    edge_foundation edge_linux_platform edge_common_interface cjson OpenSSL::Crypto)

install(TARGETS edgeos-launcher
        DESTINATION libexec/edgeos
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_EXECUTE)
