# Hard-RT coprocessor link: binary framing codec + deterministic host oracle.
add_library(edge_rt_coprocessor STATIC
    src/rt_ipc_frame.c
    src/rt_coprocessor_sim.c
)
target_include_directories(edge_rt_coprocessor PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/domain/dist_terminal/include
)
target_link_libraries(edge_rt_coprocessor PUBLIC edge_common_interface)
