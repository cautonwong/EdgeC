add_subdirectory(assembly)
add_subdirectory(app_platform)
add_subdirectory(product_skeleton)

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
