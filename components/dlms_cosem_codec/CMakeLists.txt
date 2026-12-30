# dlms-cosem-codec CBB: IEC 62056 HDLC/APDU (COSEM) + scaler_unit
# fixed-point conversion. Extracted from foundation edge_codec
# (Stage 9); consumer ports are net_buf (caller-allocated buffers)
# and hal_crypto (security association backend, consumer-owned).
if(CONFIG_EDGEC_PROTO_DLMS)
add_library(edge_dlms_cosem_codec STATIC
        src/dlms_codec.c
        src/dlms_cosem.c
        src/dlms_gbt.c
        src/dlms_hdlc.c
        src/dlms_scaler_unit.c
        src/dlms_security.c
    )
    target_include_directories(edge_dlms_cosem_codec PUBLIC include)
    target_link_libraries(edge_dlms_cosem_codec PUBLIC edge_common_interface edge_netbuf edge_crypto)
else()
add_library(edge_dlms_cosem_codec INTERFACE)
    target_include_directories(edge_dlms_cosem_codec INTERFACE include)
    target_link_libraries(edge_dlms_cosem_codec INTERFACE edge_common_interface edge_netbuf edge_crypto)
endif()
