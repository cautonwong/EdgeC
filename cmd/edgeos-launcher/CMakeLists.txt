add_executable(edgeos-launcher
    main.c
    sandbox.c
    wire.c
    eapp_verify.c
    ../../adapters/linux_platform/src/edge_sd_notify.c)

target_include_directories(edgeos-launcher PRIVATE
    ${CMAKE_SOURCE_DIR}/adapters/linux_platform/include)

find_package(OpenSSL REQUIRED)
target_link_libraries(edgeos-launcher PRIVATE
    edge_foundation edge_linux_platform edge_common_interface OpenSSL::Crypto)

install(TARGETS edgeos-launcher
        DESTINATION libexec/edgeos
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_EXECUTE)
