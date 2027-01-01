find_package(iwasm REQUIRED)
add_executable(app-host
    main.c
    script_runner.c
    no_exec_filter.c
    ${CMAKE_SOURCE_DIR}/sdk/c/edge_app_sdk.c
)

# Installed under /usr/libexec/edgeos, so the shared-library directory is
# ../../lib relative to $ORIGIN.
set_target_properties(app-host PROPERTIES
    INSTALL_RPATH "$ORIGIN/../../lib")

target_include_directories(app-host PRIVATE ${CMAKE_SOURCE_DIR}/sdk/c)
target_link_libraries(app-host PRIVATE iwasm::vmlib edge_common_interface cjson
                      edge_script_eapp_host)

install(TARGETS app-host
        DESTINATION libexec/edgeos
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_EXECUTE)
