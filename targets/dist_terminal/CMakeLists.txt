# Unified FTU/DTU composition root. Role comes from EDGEC_PRODUCT_NAME in a
# single-product build; the full build produces both edge-ftu and edge-dtu.
if(DEFINED EDGEC_PRODUCT_NAME AND NOT EDGEC_PRODUCT_NAME STREQUAL "")
    set(_dist_roles ${EDGEC_PRODUCT_NAME})
else()
    set(_dist_roles ftu dtu)
endif()

foreach(_role IN LISTS _dist_roles)
    add_executable(edge-${_role} app/main.c app/config_load.c)
    target_include_directories(edge-${_role} PRIVATE
        ${CMAKE_SOURCE_DIR}/domain/dist_terminal/include
        ${CMAKE_SOURCE_DIR}/components/acq/include
        ${CMAKE_SOURCE_DIR}/components/event/include
        ${CMAKE_SOURCE_DIR}/components/time/include
        ${CMAKE_SOURCE_DIR}/components/control/include
        ${CMAKE_SOURCE_DIR}/components/paramset/include
        ${CMAKE_SOURCE_DIR}/infra/rt_coprocessor/include
        ${CMAKE_SOURCE_DIR}/infra/iec104_transport/include
    )
    target_compile_definitions(edge-${_role} PRIVATE
        EDGEC_DIST_ROLE_${_role}=1
        EDGEC_DIST_ROLE_NAME="${_role}"
    )
    target_link_libraries(edge-${_role} PRIVATE
        edge_domain_dist_terminal
        edge_control
        edge_event
        edge_time
        edge_acq
        edge_paramset
        edge_rt_coprocessor
        edge_iec104_transport
        edge_log
        edge_common_interface
    )
    set_target_properties(edge-${_role} PROPERTIES
        OUTPUT_NAME edge-${_role}
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/products/${_role}/bin"
    )
endforeach()
