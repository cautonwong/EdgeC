# modbus-codec CBB: Modbus RTU/TCP frames, word-order and fixed-point
# register decode. Extracted from foundation edge_codec (Stage 9);
# the only consumer port is the caller-allocated net_buf buffer.
if(CONFIG_EDGEC_PROTO_MODBUS)
add_library(edge_modbus_codec STATIC
        src/modbus_codec.c
    )
    target_include_directories(edge_modbus_codec PUBLIC include)
    target_link_libraries(edge_modbus_codec PUBLIC edge_common_interface edge_netbuf)
    target_link_libraries(edge_modbus_codec PRIVATE m)
else()
add_library(edge_modbus_codec INTERFACE)
    target_include_directories(edge_modbus_codec INTERFACE include)
    target_link_libraries(edge_modbus_codec INTERFACE edge_common_interface edge_netbuf)
endif()
