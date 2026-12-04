# Example: Custom SOC Filter Algorithm Standalone Library
add_library(custom_soc_filter STATIC
    src/custom_soc_filter.c
)

target_include_directories(custom_soc_filter PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/sdk/c/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/edge_session/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/infra/drivers/io_drivers/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/foundation/include
    ${CMAKE_SOURCE_DIR}/infra/drivers/io_drivers/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
)

target_link_libraries(custom_soc_filter PRIVATE
    edge_common_interface
    m
)
