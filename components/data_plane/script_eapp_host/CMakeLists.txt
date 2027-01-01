find_package(QuickJS REQUIRED)

add_library(edge_script_eapp_host STATIC
    src/script_eapp_host.c
)

target_include_directories(edge_script_eapp_host PUBLIC include)
target_link_libraries(edge_script_eapp_host PRIVATE edge_common_interface QuickJS::QuickJS)
