# opcua-client CBB: pure-C11 OPC UA Binary subset client, SecurityPolicy None
# only, zero heap, caller-allocated storage. Default build is a static library;
# CONFIG_EDGEC_PROTO_OPCUA_CLIENT=n degrades to an interface target.
if(CONFIG_EDGEC_PROTO_OPCUA_CLIENT)
add_library(edge_opcua_client STATIC
        src/opcua_codec.c
        src/opcua_variant.c
        src/opcua_services.c
        src/opcua_client.c
        src/opcua_session.c
        src/opcua_ops.c
    )
    target_include_directories(edge_opcua_client PUBLIC include)
    target_link_libraries(edge_opcua_client PUBLIC edge_common_interface)
else()
add_library(edge_opcua_client INTERFACE)
    target_include_directories(edge_opcua_client INTERFACE include)
    target_link_libraries(edge_opcua_client INTERFACE edge_common_interface)
endif()
