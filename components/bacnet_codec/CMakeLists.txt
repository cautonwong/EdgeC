# bacnet-codec CBB: BACnet/IP + MS/TP wire codec, table-driven object
# model and server dispatch. Pure C, no heap, no globals; state lives in
# caller-allocated storage. The fd adapter wraps a caller-granted descriptor.
if(CONFIG_EDGEC_PROTO_BACNET)
add_library(edge_bacnet_codec STATIC
        src/bacnet_codec.c
        src/bacnet_fd.c
    )
    target_include_directories(edge_bacnet_codec PUBLIC include)
    target_link_libraries(edge_bacnet_codec PUBLIC edge_common_interface)
    target_link_libraries(edge_bacnet_codec PRIVATE m)
else()
add_library(edge_bacnet_codec INTERFACE)
    target_include_directories(edge_bacnet_codec INTERFACE include)
    target_link_libraries(edge_bacnet_codec INTERFACE edge_common_interface)
endif()
