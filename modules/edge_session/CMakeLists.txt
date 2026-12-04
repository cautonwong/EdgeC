add_library(edge_session STATIC
    src/session_manager.c
)

target_include_directories(edge_session PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/foundation/include
)
target_include_directories(edge_session PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)

target_link_libraries(edge_session PUBLIC
    edge_netbuf
    edge_log
)
