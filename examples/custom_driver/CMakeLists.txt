# Example: Custom Inverter Driver Standalone Library
add_library(custom_inverter_driver STATIC
    src/custom_inverter_driver.c
)

target_include_directories(custom_inverter_driver PUBLIC
    include
    ${CMAKE_SOURCE_DIR}/sdk/c/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/components/edge_session/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/infra/drivers/io_drivers/include
    ${CMAKE_SOURCE_DIR}/infra/core/include
    ${CMAKE_SOURCE_DIR}/components/edge_core/include
    ${CMAKE_SOURCE_DIR}/foundation/include
    ${CMAKE_SOURCE_DIR}/components/edge_io/include
    ${CMAKE_SOURCE_DIR}/infra/drivers/io_drivers/include
)

target_link_libraries(custom_inverter_driver PRIVATE
    edge_common_interface
)
