# taiqu-algo: optional .eapp algorithm package (TAIQU-001).
# Built only in the full build next to examples/custom_algo; never linked
# into iems/DCU product binaries.
add_library(taiqu_algo STATIC
    src/taiqu_algo.c
)
target_include_directories(taiqu_algo PUBLIC include)
target_link_libraries(taiqu_algo PRIVATE edge_common_interface)

add_executable(taiqu-algo src/main.c)
target_link_libraries(taiqu-algo PRIVATE taiqu_algo edge_common_interface)
